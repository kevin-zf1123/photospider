"""Small exact expression + directed MPFR interval oracle (not a runtime engine).

Each certificate encloses the whole declared real expression. Endpoints must
round to identical destination bits. Precision exhaustion raises
OracleUnresolved; this reference does not return an uncertified midpoint.
Production operations use native FP32/64 and do not inherit this proof method.
Requires the LP64 MPFR >=4.2 ABI, loaded locally, no network access.
"""
from __future__ import annotations
from dataclasses import dataclass
from fractions import Fraction
from math import isqrt
import ctypes as C
import ctypes.util
import os
from ieee import round_bits, info, exact


class OracleUnresolved(ArithmeticError):
    """Offline proof budget exhausted / unsupported certification case, not invalid geometry."""


@dataclass(frozen=True)
class Real:
    op: str
    args: tuple

    def __add__(self, other): return binary('add', self, other)
    def __radd__(self, other): return binary('add', other, self)
    def __sub__(self, other): return binary('sub', self, other)
    def __rsub__(self, other): return binary('sub', other, self)
    def __mul__(self, other): return binary('mul', self, other)
    def __rmul__(self, other): return binary('mul', other, self)
    def __truediv__(self, other): return binary('div', self, other)
    def __rtruediv__(self, other): return binary('div', other, self)
    def __neg__(self): return binary('mul', -1, self)
    def __pow__(self, n):
        if not isinstance(n, int): raise TypeError('use sqrt for noninteger powers')
        if n < 0: return R(1)/(self**-n)
        out, base = R(1), self
        while n:
            if n & 1: out = out*base
            base = base*base
            n >>= 1
        return out


def R(value) -> Real:
    if isinstance(value, Real): return value
    return Real('q', (Fraction(value),))


def rational(value):
    value = R(value)
    return value.args[0] if value.op == 'q' else None


def binary(op, a, b):
    a, b = R(a), R(b)
    qa, qb = rational(a), rational(b)
    if op == 'sub' and a == b: return R(0)
    if qa is not None and qb is not None:
        return R({'add': lambda: qa+qb, 'sub': lambda: qa-qb,
                  'mul': lambda: qa*qb, 'div': lambda: qa/qb}[op]())
    if op == 'add':
        if a.op == b.op == 'div' and a.args[1] == b.args[1]:
            return (a.args[0]+b.args[0])/a.args[1]
        if qa == 0: return b
        if qb == 0: return a
    if op == 'sub' and qb == 0: return a
    if op == 'mul':
        if qa == 0 or qb == 0: return R(0)
        if qa == 1: return b
        if qb == 1: return a
    if op == 'div':
        if a == b and sign(a) != 0: return R(1)
        if qb == 0: raise ZeroDivisionError('exact zero divisor')
        if qb == 1: return a
        # A zero numerator is safe only when the denominator can be proven nonzero.
        if qa == 0 and sign(b) != 0: return R(0)
    return Real(op, (a, b))


def unary(op, a):
    a = R(a)
    q = rational(a)
    if q is not None:
        if op == 'sqrt':
            if q < 0: raise ValueError('negative square root')
            n, d = isqrt(q.numerator), isqrt(q.denominator)
            if n*n == q.numerator and d*d == q.denominator: return R(Fraction(n,d))
        if op == 'log' and q <= 0: raise ValueError('nonpositive logarithm')
        if op == 'log' and q == 1: return R(0)
        if op == 'exp' and q == 0: return R(1)
        if op in ('sin', 'atan', 'asin') and q == 0: return R(0)
        if op == 'cos' and q == 0: return R(1)
        if op == 'asin' and abs(q) == 1: return q*pi()/2
    return Real(op, (a,))


def sqrt(a): return unary('sqrt', a)
def log(a): return unary('log', a)
def exp(a): return unary('exp', a)
def sin(a): return unary('sin', a)
def cos(a): return unary('cos', a)
def asin(a): return unary('asin', a)
def atan(a): return unary('atan', a)
def pi(): return Real('pi', ())


def sinpi(q):
    q = Fraction(q)
    if q.denominator == 1: return R(0)
    if q.denominator == 2:
        return R(1 if q.numerator % 4 == 1 else -1)
    return sin(pi()*q)


def cospi(q):
    q = Fraction(q)
    if q.denominator == 1: return R(1 if q.numerator % 2 == 0 else -1)
    if q.denominator == 2: return R(0)
    return cos(pi()*q)


def sincpi(q):
    q = Fraction(q)
    return R(1) if not q else sinpi(q)/(pi()*q)


def atan2(y, x):
    sy, sx = sign(y), sign(x)
    if sx == 0:
        if sy == 0: raise ValueError('atan2(0,0) is not defined by this geometry helper')
        return sy*pi()/2
    if sy == 0: return R(0) if sx > 0 else pi()
    a = atan(R(y)/R(x))
    return a if sx > 0 else a + (pi() if sy > 0 else -pi())


class _MP(C.Structure):
    _fields_ = [('precision', C.c_long), ('sign', C.c_int),
                ('exponent', C.c_long), ('limbs', C.POINTER(C.c_ulong))]


class MPFR:
    RN, RU, RD = 0, 2, 3

    def __init__(self, precision):
        path = os.environ.get('PHOTOSPIDER_ORACLE_MPFR') or ctypes.util.find_library('mpfr')
        if not path or C.sizeof(C.c_long) != 8:
            raise RuntimeError('MPFR >=4.2 on LP64 required; set PHOTOSPIDER_ORACLE_MPFR to library path')
        self.lib = C.CDLL(path)
        self.lib.mpfr_get_version.restype = C.c_char_p
        self.version = self.lib.mpfr_get_version().decode()
        if tuple(map(int,self.version.split('.')[:2])) < (4,2):
            raise RuntimeError('MPFR >=4.2 required')
        P = C.POINTER(_MP)
        self.lib.mpfr_init2.argtypes = [P,C.c_long]
        self.lib.mpfr_clear.argtypes = [P]
        self.lib.mpfr_set_str.argtypes = [P,C.c_char_p,C.c_int,C.c_int]
        self.lib.mpfr_cmp.argtypes = [P,P]
        self.lib.mpfr_cmp.restype = C.c_int
        self.lib.mpfr_number_p.argtypes = [P]
        self.lib.mpfr_number_p.restype = C.c_int
        self.lib.mpfr_get_str.argtypes = [C.c_void_p,C.POINTER(C.c_long),C.c_int,C.c_size_t,P,C.c_int]
        self.lib.mpfr_get_str.restype = C.c_void_p
        self.lib.mpfr_free_str.argtypes = [C.c_void_p]
        self.lib.mpfr_const_pi.argtypes = [P,C.c_int]
        for fn in ('sqrt','log','exp','sin','cos','asin','atan','neg'):
            getattr(self.lib,'mpfr_'+fn).argtypes = [P,P,C.c_int]
        for fn in ('add','sub','mul','div'):
            getattr(self.lib,'mpfr_'+fn).argtypes = [P,P,P,C.c_int]
        self.precision, self.values, self.cache = precision, [], {}

    def __enter__(self): return self
    def __exit__(self, *_):
        for a in reversed(self.values): self.lib.mpfr_clear(C.byref(a))
        self.values.clear()
        self.cache.clear()

    def new(self):
        if len(self.values) > 500000:
            raise OracleUnresolved('offline expression temporary limit')
        a = _MP()
        self.lib.mpfr_init2(C.byref(a),self.precision)
        self.values.append(a)
        return a

    def integer(self,n,rnd):
        a = self.new()
        # set_str returns 0 for syntactically valid input, not a rounding certificate.
        if self.lib.mpfr_set_str(C.byref(a),str(n).encode(),10,rnd) != 0:
            raise RuntimeError('MPFR integer parsing failed')
        return a

    def op(self,fn,a,b=None,rnd=RD):
        out = self.new()
        if b is None: getattr(self.lib,'mpfr_'+fn)(C.byref(out),C.byref(a),rnd)
        else: getattr(self.lib,'mpfr_'+fn)(C.byref(out),C.byref(a),C.byref(b),rnd)
        if not self.lib.mpfr_number_p(C.byref(out)):
            raise OracleUnresolved('nonfinite intermediate interval; refine or domain unsupported')
        return out

    def cmp(self,a,b): return self.lib.mpfr_cmp(C.byref(a),C.byref(b))

    def extreme(self,items,minimum):
        best = items[0]
        for a in items[1:]:
            c = self.cmp(a,best)
            if (c < 0 if minimum else c > 0): best = a
        return best

    def binary_bounds(self,fn,a,b):
        if fn == 'add': return self.op(fn,a[0],b[0],self.RD), self.op(fn,a[1],b[1],self.RU)
        if fn == 'sub': return self.op(fn,a[0],b[1],self.RD), self.op(fn,a[1],b[0],self.RU)
        if fn == 'div':
            z = self.integer(0,self.RN)
            if self.cmp(b[0],z) <= 0 <= self.cmp(b[1],z):
                raise OracleUnresolved('divisor enclosure includes zero')
        lo = [self.op(fn,x,y,self.RD) for x in a for y in b]
        hi = [self.op(fn,x,y,self.RU) for x in a for y in b]
        return self.extreme(lo,True), self.extreme(hi,False)

    def evaluate(self,value):
        value = R(value)
        if value in self.cache: return self.cache[value]
        op,args = value.op,value.args
        if op == 'q':
            q = args[0]
            # Numerator and denominator each get directed bounds, including huge ints.
            n = (self.integer(q.numerator,self.RD),self.integer(q.numerator,self.RU))
            d = (self.integer(q.denominator,self.RD),self.integer(q.denominator,self.RU))
            pair = self.binary_bounds('div',n,d)
        elif op == 'polyroot':
            coefficients,left,right = args
            # A caller-created root must have a certified isolating bracket.
            # Coefficients describe a square-free rational polynomial, descending.
            def evaluate_poly(t):
                v = Fraction(0)
                for c in coefficients: v = v*t+c
                return v
            fl,fr = evaluate_poly(left),evaluate_poly(right)
            if left == right:
                if fl != 0: raise ValueError('invalid exact root witness')
                pair = self.evaluate(R(left))
            else:
                if fl*fr >= 0: raise ValueError('root bracket must have opposite endpoint signs')
                goal = Fraction(1,1 << (self.precision+16))
                for _ in range(self.precision+4096):
                    if right-left <= goal: break
                    mid = (left+right)/2; fm = evaluate_poly(mid)
                    if fm == 0:
                        left = right = mid; break
                    if fm*fl > 0: left,fl = mid,fm
                    else: right,fr = mid,fm
                else: raise OracleUnresolved('algebraic bisection budget')
                pair = self.evaluate(R(left))[0],self.evaluate(R(right))[1]
        elif op == 'pi':
            lo,hi = self.new(),self.new()
            self.lib.mpfr_const_pi(C.byref(lo),self.RD)
            self.lib.mpfr_const_pi(C.byref(hi),self.RU)
            pair = lo,hi
        elif op in ('add','sub','mul','div'):
            pair = self.binary_bounds(op,self.evaluate(args[0]),self.evaluate(args[1]))
        else:
            lo,hi = self.evaluate(args[0])
            if op in ('sin','cos'):
                # Globally valid Lipschitz bound, without assuming a monotone period.
                width = self.op('sub',hi,lo,self.RU)
                lower = self.op('sub',self.op(op,lo,rnd=self.RD),width,self.RD)
                upper = self.op('add',self.op(op,lo,rnd=self.RU),width,self.RU)
                pair = (self.extreme([lower,self.integer(-1,self.RN)],False),
                        self.extreme([upper,self.integer(1,self.RN)],True))
            else:
                pair = self.op(op,lo,rnd=self.RD),self.op(op,hi,rnd=self.RU)
        self.cache[value] = pair
        return pair

    def fraction(self,a):
        exponent = C.c_long()
        ptr = self.lib.mpfr_get_str(None,C.byref(exponent),2,0,C.byref(a),self.RN)
        if not ptr: raise MemoryError('mpfr_get_str')
        try: digits = C.string_at(ptr).decode()
        finally: self.lib.mpfr_free_str(ptr)
        negative = digits.startswith('-')
        digits = digits.lstrip('-')
        n = int(digits,2)
        if not n: return Fraction(0)
        shift = exponent.value-len(digits)
        if abs(shift) > 1000000: raise OracleUnresolved('offline exponent-size limit')
        q = Fraction(n << shift) if shift >= 0 else Fraction(n,1 << -shift)
        return -q if negative else q


PRECISIONS = (128,256,512,1024,2048,4096,8192)


def bounds(value,precision=256):
    q = rational(value)
    if q is not None: return q,q
    with MPFR(precision) as m:
        lo,hi = m.evaluate(value)
        return m.fraction(lo),m.fraction(hi)


def sign(value):
    q = rational(value)
    if q is not None: return (q > 0)-(q < 0)
    for p in PRECISIONS:
        try:
            lo,hi = bounds(value,p)
            if lo > 0: return 1
            if hi < 0: return -1
            if lo == hi == 0: return 0
        except OracleUnresolved: pass
    raise OracleUnresolved('sign not certified; an exact boundary may need an analytic witness')


def compare(a,b): return sign(R(a)-R(b))


def floor_real(value):
    for p in PRECISIONS:
        try:
            lo,hi = bounds(value,p)
            a,b = lo.numerator//lo.denominator,hi.numerator//hi.denominator
            if a == b: return a
        except OracleUnresolved: pass
    raise OracleUnresolved('integer-boundary decision not certified')


def certify(value,dtype='Float64'):
    q = rational(value)
    if q is not None: return {'bits': round_bits(q,dtype), 'method': 'exact_rational', 'precision': 0}
    for p in PRECISIONS:
        try:
            lo,hi = bounds(value,p)
            lb,hb = round_bits(lo,dtype),round_bits(hi,dtype)
            if lb == hb: return {'bits': lb,'method': 'directed_mpfr','precision':p}
        except OracleUnresolved: pass
    raise OracleUnresolved('correct rounding not certified through 8192 bits')


def bits(value,dtype='Float64'): return certify(value,dtype)['bits']

def stored(value,dtype='Float64'):
    """Explicit RN boundary: returned rational is the stored finite destination value."""
    return exact(bits(value,dtype),dtype)


def symbolic_real(value):
    """Translate an exact SymPy expression; no evalf or approximate constants."""
    import sympy as sp
    if value==sp.pi: return pi()
    if value.is_Rational: return R(Fraction(int(value.p),int(value.q)))
    if value.func==sp.Add: return sum((symbolic_real(a) for a in value.args),R(0))
    if value.func==sp.Mul:
        result=R(1)
        for a in value.args: result=result*symbolic_real(a)
        return result
    if value.func==sp.Pow:
        a,n=value.args
        if n.is_Integer: return symbolic_real(a)**int(n)
        if n==sp.Rational(1,2): return sqrt(symbolic_real(a))
        if n==sp.Rational(-1,2): return 1/sqrt(symbolic_real(a))
    functions={sp.log:log,sp.exp:exp,sp.sin:sin,sp.cos:cos,sp.asin:asin,sp.atan:atan}
    if value.func in functions: return functions[value.func](symbolic_real(value.args[0]))
    raise OracleUnresolved('unsupported exact symbolic expression: '+str(value.func))
