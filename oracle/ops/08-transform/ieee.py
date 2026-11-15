"""Independent IEEE-754 codecs for mathematical reference values.

No numpy, production kernel, image library or host floating-point arithmetic is
used for rounding. Float input is interpreted as its already stored binary64.
Prefer Fraction or explicit bits when constructing a reference input.
"""
from __future__ import annotations
from fractions import Fraction
import struct

FORMATS = {'Float32': (23, 8, 127, 32), 'Float64': (52, 11, 1023, 64)}


def info(dtype: str) -> tuple[int, int, int, int]:
    try:
        return FORMATS[dtype]
    except KeyError as exc:
        raise ValueError('oracle floating dtype must be Float32 or Float64') from exc


def pow2(n: int) -> Fraction:
    return Fraction(1 << n) if n >= 0 else Fraction(1, 1 << -n)


def floor_log2(x: Fraction) -> int:
    if x <= 0:
        raise ValueError('log2 exponent requires a positive finite value')
    n = x.numerator.bit_length() - x.denominator.bit_length()
    return n - 1 if x < pow2(n) else n


def rne_integer(x: Fraction) -> int:
    """Nearest integer, ties to even (also valid for negative x)."""
    q, r = divmod(x.numerator, x.denominator)
    return q + int(2*r > x.denominator or (2*r == x.denominator and q & 1))


def round_bits(value: Fraction | int, dtype: str = 'Float64', *, negative_zero: bool = False) -> int:
    f, e, bias, width = info(dtype)
    x = Fraction(value)
    sign = int(x < 0 or (not x and negative_zero)) << (width-1)
    x = abs(x)
    if not x:
        return sign
    emin, emax = 1-bias, bias
    exponent = max(emin, floor_log2(x))
    significand = rne_integer(x / pow2(exponent-f))
    if significand >= 1 << (f+1):
        significand >>= 1
        exponent += 1
    if exponent > emax:
        return sign | (((1 << e)-1) << f)
    if significand < 1 << f:
        return sign | significand
    return sign | ((exponent+bias) << f) | (significand-(1 << f))


def classify(bits: int, dtype: str = 'Float64') -> str:
    f, e, _, width = info(dtype)
    if not isinstance(bits, int) or not 0 <= bits < 1 << width:
        raise ValueError('bit pattern outside dtype width')
    exp = bits >> f & ((1 << e)-1)
    mantissa = bits & ((1 << f)-1)
    if exp == (1 << e)-1:
        return 'nan' if mantissa else 'inf'
    return 'finite'


def exact(bits: int, dtype: str = 'Float64') -> Fraction:
    f, e, bias, width = info(dtype)
    if classify(bits, dtype) != 'finite':
        raise ValueError('non-finite bit pattern has no rational value')
    exp = bits >> f & ((1 << e)-1)
    mantissa = bits & ((1 << f)-1)
    value = Fraction(mantissa if exp == 0 else (1 << f)+mantissa) * pow2((1-bias if exp == 0 else exp-bias)-f)
    return -value if bits >> (width-1) else value


def from_float(value: float, dtype: str = 'Float64') -> int:
    """I/O convenience only; NOT a correctly-rounded arbitrary-real oracle."""
    return int.from_bytes(struct.pack('>f' if dtype == 'Float32' else '>d', value), 'big')


def to_float(bits: int, dtype: str = 'Float64') -> float:
    width = info(dtype)[3]
    return struct.unpack('>f' if dtype == 'Float32' else '>d', bits.to_bytes(width//8, 'big'))[0]


def hex_bits(bits: int, dtype: str = 'Float64') -> str:
    return f'0x{bits:0{info(dtype)[3]//4}x}'


def quiet_nan(bits: int, dtype: str) -> int:
    if classify(bits, dtype) != 'nan':
        raise ValueError('expected NaN')
    return bits | (1 << (info(dtype)[0]-1))


def canonical_nan(dtype: str) -> int:
    f, e, _, _ = info(dtype)
    return (((1 << e)-1) << f) | (1 << (f-1))
