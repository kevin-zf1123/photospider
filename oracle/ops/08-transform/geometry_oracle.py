"""Exact small geometry models. Explicit output rounding is performed by callers.

Rational helpers describe real mathematical results; *_bits entry points round
once to represent a mathematical reference value, without constraining native
production intermediates. Dense nested lists are only an offline transport.
"""
from __future__ import annotations
from fractions import Fraction as F
from real_oracle import R, bits, sign, sinpi, cospi, stored, compare


def center(x,y,origin=(0,0)):
    return F(origin[0])+x+F(1,2),F(origin[1])+y+F(1,2)


def crop(image,x,y,w,h):
    if min(w,h)<=0 or min(x,y)<0 or y+h>len(image) or x+w>len(image[0]): raise ValueError('crop outside source')
    return [[list(p) for p in row[x:x+w]] for row in image[y:y+h]]


def pad(image,left,top,right,bottom,fill,*,boundary_x='constant',boundary_y='constant'):
    """Opaque-bit integer padding; x/y boundary policies are independent."""
    from sampling_oracle import boundary_index
    if min(left,top,right,bottom)<0: raise ValueError('negative padding')
    h,w=len(image),len(image[0]); c=len(image[0][0])
    if len(fill)!=c: raise ValueError('padding fill shape')
    out=[]
    for y in range(h+top+bottom):
        row=[]
        for x in range(w+left+right):
            ix=boundary_index(x-left,w,boundary_x)
            iy=boundary_index(y-top,h,boundary_y)
            row.append(list(fill if ix is None or iy is None else image[iy][ix]))
        out.append(row)
    return out


def flip(image,x=False,y=False):
    rows=image[::-1] if y else image
    return [[list(p) for p in (row[::-1] if x else row)] for row in rows]


def transpose(image):
    return [[list(image[y][x]) for y in range(len(image))] for x in range(len(image[0]))]


def rotate_quarter(image,k):
    k=k%4
    out=image
    for _ in range(k): out=flip(transpose(out),x=True)
    return [[list(p) for p in row] for row in out]


def matmul(a,b):
    return [[sum((R(a[i][k])*R(b[k][j]) for k in range(len(b))),R(0))
             for j in range(len(b[0]))] for i in range(len(a))]


def solve(a,b):
    """Exact expression Gauss-Jordan with certified nonzero pivots (small systems)."""
    n=len(a)
    if n==0 or len(b)!=n or any(len(row)!=n for row in a): raise ValueError('square system required')
    if n>32: raise ValueError('offline dense solve limited to 32 unknowns')
    m=[[R(v) for v in row]+[R(b[i])] for i,row in enumerate(a)]
    for col in range(n):
        pivot=next((i for i in range(col,n) if sign(m[i][col]) != 0),None)
        if pivot is None: raise ValueError('singular system')
        m[col],m[pivot]=m[pivot],m[col]
        p=m[col][col]
        m[col]=[v/p for v in m[col]]
        m[col][col]=R(1) # Exact identity from a certified nonzero pivot.
        for i in range(n):
            if i==col: continue
            q=m[i][col]
            if sign(q)==0: continue
            m[i]=[v-q*z for v,z in zip(m[i],m[col])]
            m[i][col]=R(0)
    return [row[-1] for row in m]


def inverse(a):
    cols=[solve(a,[int(i==j) for i in range(len(a))]) for j in range(len(a))]
    return [list(row) for row in zip(*cols)]


def affine_point(p,matrix,direction='inverse'):
    if len(matrix)!=2 or any(len(row)!=3 for row in matrix): raise ValueError('affine matrix must be 2x3')
    m=[[R(v) for v in row] for row in matrix]+[[R(0),R(0),R(1)]]
    if direction=='forward': m=inverse(m)
    elif direction!='inverse': raise ValueError('matrix direction')
    return tuple(sum((m[i][j]*v for j,v in enumerate((*p,1))),R(0)) for i in range(2))


def affine_bits(p,matrix,direction='inverse',dtype='Float64'):
    return tuple(bits(v,dtype) for v in affine_point(p,matrix,direction))


def build_affine_matrix(*,translation=(0,0),pivot=(0,0),scale=(1,1),shear=(0,0),angle_deg=0,dtype='Float64'):
    # Positive angle is clockwise in the +Y-down coordinate system.
    c,s=cospi(F(angle_deg)/180),sinpi(F(angle_deg)/180)
    Rm=[[c,-s,R(0)],[s,c,R(0)],[R(0),R(0),R(1)]]
    S=[[scale[0],0,0],[0,scale[1],0],[0,0,1]]
    H=[[1,shear[0],0],[shear[1],1+F(shear[1])*F(shear[0]),0],[0,0,1]]
    T0=[[1,0,-F(pivot[0])],[0,1,-F(pivot[1])],[0,0,1]]
    T1=[[1,0,F(pivot[0])+F(translation[0])],[0,1,F(pivot[1])+F(translation[1])],[0,0,1]]
    out=matmul(matmul(matmul(matmul(T1,Rm),H),S),T0)
    return [[bits(v,dtype) for v in row] for row in out[:2]]


def homography_point(p,matrix,direction='inverse'):
    m=inverse(matrix) if direction=='forward' else [[R(v) for v in row] for row in matrix]
    if direction not in ('inverse','forward'): raise ValueError('matrix direction')
    z=[sum((m[i][j]*v for j,v in enumerate((*p,1))),R(0)) for i in range(3)]
    if sign(z[2])==0: return (R(0),R(0)),False
    return (z[0]/z[2],z[1]/z[2]),True


def homography_bits(p,matrix,direction='inverse',dtype='Float64'):
    q,valid=homography_point(p,matrix,direction)
    return tuple(bits(v,dtype) for v in q),valid


def solve_corner_pin(source,target):
    """Rational projective nullspace, no fixed h22 normalization assumption.

    Returns exact rational H normalized by the first nonzero row-major entry.
    SymPy is confined to this independent algebraic witness.
    """
    import sympy as sp
    if len(source)!=4 or len(target)!=4: raise ValueError('four corner pairs required')
    def q(v):
        v=F(v); return sp.Rational(v.numerator,v.denominator)
    A=[]
    for (x,y),(u,v) in zip(source,target):
        x,y,u,v=map(q,(x,y,u,v))
        A += [[x,y,1,0,0,0,-u*x,-u*y,-u], [0,0,0,x,y,1,-v*x,-v*y,-v]]
    ns=sp.Matrix(A).nullspace()
    if len(ns)!=1: raise ValueError('nonunique corner homography')
    h=list(ns[0]); first=next(z for z in h if z!=0)
    h=[z/first for z in h]
    M=sp.Matrix(3,3,h)
    if M.det()==0: raise ValueError('singular corner homography')
    out=[[F(v) for v in row] for row in M.tolist()]
    for p,targetp in zip(source,target):
        z,valid=homography_point(p,out)
        if not valid or any(compare(a,b) for a,b in zip(z,targetp)): raise ValueError('corner lies on projective pole')
    return out


def decode_st(uv,width,height,*,origin=(0,0),convention='edge',v_axis='down',encoded_valid=1):
    """Decode already-unassociated raw ST; the validity mask is independent data."""
    if min(width,height)<=0: raise ValueError('positive canvas required')
    if encoded_valid not in (0,1): raise ValueError('encoded validity mask')
    if not encoded_valid: return (F(0),F(0)),False
    u,v=map(F,uv)
    if v_axis=='up': v=1-v
    elif v_axis!='down': raise ValueError('v_axis')
    if convention=='edge': return (F(origin[0])+width*u,F(origin[1])+height*v),True
    if convention=='center':
        return (F(origin[0])+F(1,2)+(width-1)*u,F(origin[1])+F(1,2)+(height-1)*v),True
    raise ValueError('normalization convention')


def decode_displacement(encoded,*,scale,offset,axis_sign=(1,1),units='pixels',canvas_size=None):
    if len(encoded)!=2 or len(scale)!=2 or len(offset)!=2 or len(axis_sign)!=2:
        raise ValueError('two displacement components required')
    if any(s not in (-1,1) for s in axis_sign): raise ValueError('axis_sign')
    factors=(1,1)
    if units=='fraction_of_extent':
        if canvas_size is None or min(canvas_size)<=0: raise ValueError('extent units require a canvas')
        factors=canvas_size
    elif units!='pixels': raise ValueError('displacement units')
    return tuple(F(s)*F(k)*(F(e)-F(o))*F(n) for e,o,k,s,n in zip(encoded,offset,scale,axis_sign,factors))


def displacement_to_map(p,d): return tuple(F(a)+F(b) for a,b in zip(p,d))
def map_to_displacement(p,m): return tuple(F(b)-F(a) for a,b in zip(p,m))


def bilerp_map(field,p,valid=None,*,origin=(0,0),outside='invalid'):
    """Exact bilinear reconstruction of map controls in their center-domain."""
    h,w=len(field),len(field[0]); tx=F(p[0])-origin[0]-F(1,2); ty=F(p[1])-origin[1]-F(1,2)
    inside=0<=tx<=w-1 and 0<=ty<=h-1
    if not inside:
        if outside=='invalid': return (R(0),R(0)),False
        if outside!='clamp': raise ValueError('outside policy')
        tx=max(F(0),min(F(w-1),tx)); ty=max(F(0),min(F(h-1),ty))
    from sampling_oracle import axis_taps
    xt,yt=axis_taps(tx),axis_taps(ty)
    taps=[(y,x,wx*wy) for y,wy in yt for x,wx in xt if sign(wx*wy)]
    if valid is not None and any(valid[y][x]!=1 for y,x,_ in taps): return (R(0),R(0)),False
    return tuple(sum((ww*F(field[y][x][c]) for y,x,ww in taps),R(0)) for c in range(2)),True


def compose_maps(outer,inner_point,inner_valid,outer_valid=None,*,origin=(0,0),outside='invalid',dtype='Float64'):
    if not inner_valid: return (0,0),False
    p,v=bilerp_map(outer,inner_point,outer_valid,origin=origin,outside=outside)
    return tuple(bits(z,dtype) for z in p),v


def reformat_point(p,src_size,dst_size,*,src_origin=(0,0),dst_origin=(0,0),mode='fit',
                   src_aspect=1,dst_aspect=1,align=(F(1,2),F(1,2))):
    """Exact inverse canvas map for reference comparison."""
    sw,sh=src_size; dw,dh=dst_size
    sa,da=F(src_aspect),F(dst_aspect); ax,ay=map(F,align)
    if min(sw,sh,dw,dh)<=0 or min(sa,da)<=0: raise ValueError('positive extents/aspects required')
    if not (0<=ax<=1 and 0<=ay<=1): raise ValueError('alignment outside [0,1]')
    if mode=='stretch': cw,ch=F(dw),F(dh)
    elif mode in ('fit','fill'):
        ratios=F(dw)*da/(sw*sa),F(dh,sh)
        k=min(ratios) if mode=='fit' else max(ratios)
        cw,ch=k*sw*sa/da,k*sh
    else: raise ValueError('reformat mode')
    left,top=F(dst_origin[0])+(dw-cw)*ax,F(dst_origin[1])+(dh-ch)*ay
    q=(F(src_origin[0])+(F(p[0])-left)*sw/cw,
       F(src_origin[1])+(F(p[1])-top)*sh/ch)
    valid=left<=F(p[0])<left+cw and top<=F(p[1])<top+ch
    return q,valid
