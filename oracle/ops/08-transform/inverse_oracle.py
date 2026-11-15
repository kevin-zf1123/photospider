"""Exact global inversion of small piecewise triangular / bilinear sampled maps.

Enumerates all defined cells, retains mirrored and singular candidates, dedupes
shared-edge source points exactly, and separates continuum from a unique root.
Algebraic signs use SymPy's exact symbolic predicates, never float tolerances.
"""
from __future__ import annotations
from fractions import Fraction as F
import sympy as sp
from real_oracle import R, sqrt, bits, OracleUnresolved


def Q(v):
    if isinstance(v,sp.Basic): return v
    v=F(v); return sp.Rational(v.numerator,v.denominator)


def algebraic_real(v):
    v=sp.simplify(v)
    if v.is_Rational: return R(F(int(v.p),int(v.q)))
    if v.func==sp.Add: return sum((algebraic_real(a) for a in v.args),R(0))
    if v.func==sp.Mul:
        out=R(1)
        for a in v.args: out=out*algebraic_real(a)
        return out
    if v.func==sp.Pow:
        a,n=v.args
        if n.is_Integer: return algebraic_real(a)**int(n)
        if n==sp.Rational(1,2): return sqrt(algebraic_real(a))
        if n==sp.Rational(-1,2): return R(1)/sqrt(algebraic_real(a))
    raise OracleUnresolved('algebraic expression not represented by the radical certificate adapter')


def sgn(v):
    v=sp.simplify(v)
    if v==0: return 0
    if v.is_positive is True: return 1
    if v.is_negative is True: return -1
    raise OracleUnresolved('symbolic algebraic sign not proven')


def cross(a,b): return sp.expand(a[0]*b[1]-a[1]*b[0])
def sub(a,b): return tuple(x-y for x,y in zip(a,b))
def add(a,b): return tuple(x+y for x,y in zip(a,b))
def mul(a,s): return tuple(x*s for x in a)
def inside01(v): return sgn(v)>=0 and sgn(1-v)>=0


def triangle_roots(source,target,p):
    """Return [(source_coordinate,det)], continuum flag; includes singular vertices."""
    a,b,c=target; u,v=sub(b,a),sub(c,a); r=sub(p,a)
    det=cross(u,v)
    if sgn(det):
        s=cross(r,v)/det; t=cross(u,r)/det
        if sgn(s)>=0 and sgn(t)>=0 and sgn(1-s-t)>=0:
            root=add(source[0],add(mul(sub(source[1],source[0]),s),mul(sub(source[2],source[0]),t)))
            # Source triangle orientation is explicitly included in the Jacobian.
            src_det=cross(sub(source[1],source[0]),sub(source[2],source[0]))
            return [(tuple(map(sp.simplify,root)),sp.simplify(det/src_det))],False
        return [],False
    direction=u if any(sgn(z) for z in u) else v
    if not any(sgn(z) for z in direction):
        return [], all(sgn(z)==0 for z in r)
    if sgn(cross(r,direction)): return [],False
    axis=0 if sgn(direction[0]) else 1
    values=[z[axis] for z in target]; q=p[axis]
    lo=min(values); hi=max(values)
    if sgn(q-lo)<0 or sgn(hi-q)<0: return [],False
    hits=[i for i,z in enumerate(values) if sgn(z-q)==0]
    if q in (lo,hi) and len(hits)==1: return [(source[hits[0]],sp.S.Zero)],False
    return [],True


def bilinear_roots(corners,p):
    """Corners order TL,TR,BL,BR; roots in closed [0,1]^2.

    Elimination has explicit zero-leading / identically-zero branches. A scalar
    collapsed bilinear patch reaches extrema at corners; a unique extremal
    corner is retained as singular, not silently discarded.
    """
    a=corners[0]; b=sub(corners[1],a); c=sub(corners[2],a)
    d=add(sub(corners[3],corners[1]),sub(a,corners[2])); A=sub(p,a)
    z=sp.Symbol('z',real=True)
    poly=sp.Poly(cross(A,c)+(cross(A,d)-cross(b,c))*z-cross(b,d)*z*z,z)
    swapped=False
    if poly.is_zero:
        b,c=c,b; swapped=True
        poly=sp.Poly(cross(A,c)+(cross(A,d)-cross(b,c))*z-cross(b,d)*z*z,z)
    if poly.is_zero:
        # Both resultants vanish: test whether the image lies on a line through p.
        vectors=[b,c,d]
        direction=next((v for v in vectors if any(sgn(t) for t in v)),None)
        if direction is None: return [],all(sgn(t)==0 for t in A)
        if any(sgn(cross(v,direction)) for v in vectors) or sgn(cross(A,direction)):
            # A genuinely two-dimensional degeneracy must not be guessed away.
            raise OracleUnresolved('unclassified identically-zero resultant')
        axis=0 if sgn(direction[0]) else 1
        vals=[q[axis] for q in corners]; q=p[axis]
        lo,hi=min(vals),max(vals)
        if sgn(q-lo)<0 or sgn(hi-q)<0: return [],False
        hits=[i for i,vv in enumerate(vals) if sgn(vv-q)==0]
        if q in (lo,hi) and len(hits)==1:
            st=((0,0),(1,0),(0,1),(1,1))[hits[0]]
            return [(tuple(map(Q,st)),sp.S.Zero)],False
        return [],True
    candidates=sp.solve(poly.as_expr(),z)
    roots=[]; continuum=False
    for s in candidates:
        if s.is_real is False: continue
        if s.is_real is not True: raise OracleUnresolved('root reality undecided')
        if not inside01(s): continue
        e=add(c,mul(d,s)); n=sub(A,mul(b,s))
        if all(sgn(v)==0 for v in e):
            if all(sgn(v)==0 for v in n): continuum=True
            continue
        axis=0 if sgn(e[0]) else 1
        t=sp.simplify(n[axis]/e[axis])
        if not inside01(t): continue
        if any(sgn(v) for v in sub(add(mul(b,s),add(mul(c,t),mul(d,s*t))),A)): continue
        determinant=cross(add(b,mul(d,t)),add(c,mul(d,s)))
        if swapped:
            st=(t,s); determinant=-determinant
        else: st=(s,t)
        roots.append((tuple(map(sp.simplify,st)),sp.simplify(determinant)))
    return roots,continuum


def invert_point(field,p,*,model='bilinear',valid=None,origin=(0,0),orientation='positive',dtype='Float64'):
    h,w=len(field),len(field[0])
    if h<2 or w<2: raise ValueError('inverse source must have H,W>=2')
    if h*w>4096: raise ValueError('offline oracle grid limit is 4096 controls')
    if orientation not in ('positive','any_nonzero'): raise ValueError('orientation')
    if model not in ('triangulated','bilinear'): raise ValueError('model')
    if valid is None: valid=[[1]*w for _ in range(h)]
    if len(valid)!=h or any(len(row)!=w for row in valid): raise ValueError('valid shape')
    for row in valid:
        if any(v not in (0,1) for v in row): raise ValueError('invalid mask code')
    # Full-domain validation of defined controls, including points not near query.
    controls=[[tuple(map(Q,field[y][x])) if valid[y][x] else None for x in range(w)] for y in range(h)]
    p=tuple(map(Q,p)); roots=[]; continuum=False
    for y in range(h-1):
        for x in range(w-1):
            ids=((y,x),(y,x+1),(y+1,x),(y+1,x+1))
            corners=[controls[j][i] for j,i in ids]
            base=(Q(origin[0])+x+sp.Rational(1,2),Q(origin[1])+y+sp.Rational(1,2))
            source=[add(base,z) for z in ((0,0),(1,0),(0,1),(1,1))]
            if model=='bilinear':
                if any(c is None for c in corners): continue
                found,cont=bilinear_roots(corners,p)
                roots += [(add(base,st),det) for st,det in found]; continuum |= cont
            else:
                for tri in ((0,1,3),(0,3,2)):
                    if any(corners[i] is None for i in tri): continue
                    found,cont=triangle_roots([source[i] for i in tri],[corners[i] for i in tri],p)
                    roots += found; continuum |= cont
    unique={}
    for point,det in roots:
        key=tuple(map(sp.simplify,point))
        unique.setdefault(key,[]).append(det)
    reason=2 if continuum or len(unique)>1 else 1 if not unique else 0
    point=None
    if reason==0:
        point,dets=next(iter(unique.items()))
        if any(sgn(d)==0 or (orientation=='positive' and sgn(d)<0) for d in dets): reason=3
    return {'map_bits': tuple(bits(algebraic_real(v),dtype) for v in point) if reason==0 else (0,0),
            'valid':int(reason==0),'reason':reason,'distinct_roots':len(unique),'continuum':continuum,
            'exact_roots':[[str(v) for v in key] for key in unique]}
