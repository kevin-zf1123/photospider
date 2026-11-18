"""GEO-03 / GEO-06 / GEO-15A,B: independent pointwise resampling oracles.

Images here are small nested [H][W][C] lists of IEEE bit patterns. This is an
oracle transport, NOT the proposed planar production tensor ABI. Coordinates
and rational controls are exact Fraction values, not inferred normalized UVs.
"""
from __future__ import annotations
from fractions import Fraction as F
from ieee import exact, round_bits, classify, quiet_nan, canonical_nan, info
from real_oracle import R, rational, compare, bits, sincpi, sign


def boundary_index(i: int, n: int, mode: str) -> int | None:
    if n <= 0: raise ValueError('positive extent required')
    if 0 <= i < n: return i
    if mode == 'constant': return None
    if mode == 'clamp': return max(0,min(n-1,i))
    if mode == 'wrap': return i % n
    if mode == 'reflect_edge':
        j = i % (2*n)
        return j if j < n else 2*n-1-j
    if mode in ('reflect_101','reflect101'): # latter is a test-transport alias, not a spec enum
        if n == 1: return 0
        j = i % (2*n-2)
        return j if j < n else 2*n-2-j
    raise ValueError('unknown boundary mode')


def kernel_value(x, kernel='linear', *, a=F(-1,2), B=F(1,3), C=F(1,3)):
    x = abs(F(x))
    if kernel == 'linear': return R(max(F(0),1-x))
    if kernel == 'keys_a':
        a = F(a)
        if not -1 <= a <= 0: raise ValueError('Keys a outside [-1,0]')
        if x < 1: return R((a+2)*x**3-(a+3)*x**2+1)
        if x < 2: return R(a*x**3-5*a*x**2+8*a*x-4*a)
        return R(0)
    if kernel == 'mitchell_bc':
        B,C = F(B),F(C)
        if B < 0 or C < 0 or B+2*C != 1: raise ValueError('Mitchell requires B,C>=0 and B+2C=1')
        if x < 1: return R(((12-9*B-6*C)*x**3+(-18+12*B+6*C)*x**2+6-2*B)/6)
        if x < 2: return R(((-B-6*C)*x**3+(6*B+30*C)*x**2+(-12*B-48*C)*x+8*B+24*C)/6)
        return R(0)
    if kernel in ('lanczos2','lanczos3'):
        radius = int(kernel[-1])
        return sincpi(x)*sincpi(x/radius) if x < radius else R(0)
    raise ValueError('unsupported reconstruction kernel')


def axis_taps(t, kernel='linear', *, stretch=1, **kwargs):
    """t uses integer pixel centers. Return normalized nonzero infinite-lattice taps."""
    t,stretch = F(t),F(stretch)
    if stretch < 1: raise ValueError('stretch must be >=1')
    if kernel == 'nearest':
        if stretch != 1: raise ValueError('nearest has no stretched kernel')
        return [(int((t+F(1,2))//1),R(1))]
    radius = 1 if kernel == 'linear' else int(kernel[-1]) if kernel.startswith('lanczos') else 2
    left,right = (t-radius*stretch)//1,(t+radius*stretch)//1
    taps = []
    if right-left > 100000: raise ValueError('offline tap limit')
    for i in range(int(left),int(right)+1):
        weight = kernel_value((t-i)/stretch,kernel,**kwargs)/stretch
        if sign(weight): taps.append((i,weight))
    norm = sum((w for _,w in taps),R(0))
    if compare(norm,0) == 0: raise ValueError('zero normalization')
    return [(i,w/norm) for i,w in taps]


def area_axis(left, right):
    left,right = F(left),F(right)
    if right <= left: raise ValueError('positive footprint required')
    return [(i,R((min(right,i+1)-max(left,i))/(right-left)))
            for i in range(int(left//1),int(-(-right//1))) if min(right,i+1) > max(left,i)]


def weighted_raw(taps, dtype='Float64') -> int:
    """taps=(original_y, original_x, exact_real_weight, source_bits).

    The oracle chooses a deterministic NaN payload and evaluates the ideal sum.
    Production arithmetic does not inherit that payload choice or final rounding.
    """
    taps = sorted((y,x,R(w),b) for y,x,w,b in taps if sign(w))
    if not taps: raise ValueError('empty normalized filter support')
    if len(taps) == 1 and compare(taps[0][2],1) == 0: return taps[0][3]
    for _,_,_,b in taps:
        if classify(b,dtype) == 'nan': return quiet_nan(b,dtype)
    inf_signs = set()
    width = info(dtype)[3]
    for _,_,w,b in taps:
        if classify(b,dtype) == 'inf':
            inf_signs.add(sign(w)*(-1 if b >> (width-1) else 1))
    if len(inf_signs) == 2: return canonical_nan(dtype)
    if inf_signs:
        f,e,_,width = info(dtype)
        return (((1 << e)-1) << f) | ((1 << (width-1)) if -1 in inf_signs else 0)
    return bits(sum((w*exact(b,dtype) for _,_,w,b in taps),R(0)),dtype)




def gather(image, xtaps, ytaps, *, border='clamp', border_value=None, boundary_x=None, boundary_y=None):
    h,w,c=len(image),len(image[0]),len(image[0][0])
    bx=border if boundary_x is None else boundary_x
    by=border if boundary_y is None else boundary_y
    if 'constant' in (bx,by) and (border_value is None or len(border_value) != c):
        raise ValueError('constant boundary requires explicit C-channel border_value')
    out=[]
    in_bounds=True
    for y,wy in ytaps:
        for x,wx in xtaps:
            weight=wx*wy
            if sign(weight) == 0: continue
            in_bounds &= 0 <= x < w and 0 <= y < h
            xi,yi=boundary_index(x,w,bx),boundary_index(y,h,by)
            pixel=border_value if xi is None or yi is None else image[yi][xi]
            out.append((y,x,weight,pixel))
    return out,in_bounds


def sample(image,x,y,*,dtype='Float64',kernel='linear',origin=(0,0),border='clamp',
           border_value=None,stretch=(1,1),boundary_x=None,boundary_y=None,**kwargs):
    """Pointwise raw reconstruction; each channel uses the same support weights."""
    xtaps=axis_taps(F(x)-origin[0]-F(1,2),kernel,stretch=stretch[0],**kwargs)
    ytaps=axis_taps(F(y)-origin[1]-F(1,2),kernel,stretch=stretch[1],**kwargs)
    taps,inside=gather(image,xtaps,ytaps,border=border,border_value=border_value,
                      boundary_x=boundary_x,boundary_y=boundary_y)
    result=[weighted_raw([(yy,xx,ww,p[c]) for yy,xx,ww,p in taps],dtype)
            for c in range(len(image[0][0]))]
    return result,inside


def remap_point(image,xy,map_valid,*,invalid_value,dtype='Float64',**kwargs):
    if map_valid not in (0,1): raise ValueError('valid mask must be 0 or 1')
    if not map_valid: return list(invalid_value),0,False
    result,inside=sample(image,xy[0],xy[1],dtype=dtype,**kwargs)
    return result,1,inside


def resize(image,out_w,out_h,*,dtype='Float64',kernel='linear',antialias=None,**kwargs):
    h,w=len(image),len(image[0])
    if kernel=='nearest' and antialias is True: raise ValueError('nearest has no antialias option')
    if antialias is None: antialias=kernel!='nearest'
    if out_w<=0 or out_h<=0: raise ValueError('nonpositive output shape')
    ox,oy=map(F,kwargs.get('origin',(0,0)))
    result=[]
    for y in range(out_h):
        row=[]
        for x in range(out_w):
            if kernel=='area':
                xt=area_axis(F(x*w,out_w),F((x+1)*w,out_w))
                yt=area_axis(F(y*h,out_h),F((y+1)*h,out_h))
                taps,_=gather(image,xt,yt)
                pixel=[weighted_raw([(yy,xx,ww,p[c]) for yy,xx,ww,p in taps],dtype)
                       for c in range(len(image[0][0]))]
            else:
                stretch=(max(F(1),F(w,out_w)),max(F(1),F(h,out_h))) if antialias else (1,1)
                pixel,_=sample(image,ox+F((2*x+1)*w,2*out_w),oy+F((2*y+1)*h,2*out_h),
                               dtype=dtype,kernel=kernel,stretch=stretch,**kwargs)
            row.append(pixel)
        result.append(row)
    return result


def build_box_mip_pyramid(image,dtype='Float64'):
    levels=[image]
    while len(image)>1 or len(image[0])>1:
        image=resize(image,(len(image[0])+1)//2,(len(image)+1)//2,dtype=dtype,kernel='area')
        levels.append(image)
    return levels


def sample_mip_trilinear(levels,x,y,lod,*,dtype='Float64',origin=(0,0),**kwargs):
    lod=max(F(0),min(F(len(levels)-1),F(lod)))
    k=int(lod//1); t=lod-k
    w0,h0=len(levels[0][0]),len(levels[0])
    def level(i):
        image=levels[i]
        return sample(image,(F(x)-origin[0])*len(image[0])/w0,
                      (F(y)-origin[1])*len(image)/h0,dtype=dtype,**kwargs)[0]
    a=level(k)
    if t == 0: return a
    b=level(k+1)
    return [weighted_raw([(0,0,R(1-t),u),(0,1,R(t),v)],dtype) for u,v in zip(a,b)]
