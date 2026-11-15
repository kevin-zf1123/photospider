"""GEO-10 / GEO-11 small exact or directed-certified deformation references."""
from __future__ import annotations
from fractions import Fraction as F
from real_oracle import R, sqrt, log, sinpi, cospi, sign, compare, bits, stored, rational
from geometry_oracle import solve, center, bilerp_map
from ieee import exact


def _controls(target,source):
    p=[tuple(map(F,v)) for v in target]; q=[tuple(map(F,v)) for v in source]
    if len(p)!=len(q) or len(p)<3 or any(len(v)!=2 for v in p+q): raise ValueError('N>=3 paired 2D handles required')
    if len(set(p))!=len(p): raise ValueError('duplicate target handles')
    noncollinear=any((p[i][0]-p[0][0])*(p[j][1]-p[0][1])-(p[j][0]-p[0][0])*(p[i][1]-p[0][1])
                     for i in range(1,len(p)) for j in range(i+1,len(p)))
    if not noncollinear: raise ValueError('collinear target handles')
    return p,q


def bilinear_grid(nodes,p,*,origin=(0,0),spacing=(1,1),valid=None):
    if min(spacing)<=0 or len(nodes)<2 or len(nodes[0])<2: raise ValueError('grid descriptor')
    local=tuple((F(v)-F(o))/F(h)+F(1,2) for v,o,h in zip(p,origin,spacing))
    return bilerp_map(nodes,local,valid)


def cubic_basis(t):
    t=F(t)
    if not 0<=t<=1: raise ValueError('basis fraction')
    return ((1-t)**3/6,(3*t**3-6*t*t+4)/6,(-3*t**3+3*t*t+3*t+1)/6,t**3/6)


def bspline_ffd(displacements,p,*,origin=(0,0),spacing=(1,1),valid=None):
    h,w=len(displacements),len(displacements[0])
    if min(spacing)<=0 or min(w,h)<4: raise ValueError('FFD descriptor')
    uv=[(F(v)-F(o))/F(s) for v,o,s in zip(p,origin,spacing)]
    ix,iy=[int(t//1) for t in uv]; bx,by=cubic_basis(uv[0]-ix),cubic_basis(uv[1]-iy)
    if ix-1<0 or ix+2>=w or iy-1<0 or iy+2>=h: return (R(0),R(0)),False
    taps=[]
    for j,wy in enumerate(by):
        for i,wx in enumerate(bx):
            weight=wx*wy
            if not weight: continue
            x,y=ix+i-1,iy+j-1
            if not (0<=x<w and 0<=y<h) or (valid is not None and valid[y][x]!=1): return (R(0),R(0)),False
            taps.append((y,x,weight))
    out=tuple(R(F(p[c])+sum((ww*F(displacements[y][x][c]) for y,x,ww in taps),F(0))) for c in range(2))
    return out,True


def mls(target,source,point,*,model='affine',exponent=1):
    p,q=_controls(target,source); point=tuple(map(F,point))
    if exponent not in range(1,9): raise ValueError('MLS integer exponent must be 1..8')
    if model not in ('affine','similarity','rigid'): raise ValueError('MLS model')
    if point in p: return tuple(map(R,q[p.index(point)])),True
    weights=[1/sum((x-y)**2 for x,y in zip(point,v))**exponent for v in p]
    W=sum(weights)
    pc=tuple(sum(w*v[c] for w,v in zip(weights,p))/W for c in range(2))
    qc=tuple(sum(w*v[c] for w,v in zip(weights,q))/W for c in range(2))
    u=[tuple(v[c]-pc[c] for c in range(2)) for v in p]
    v=[tuple(z[c]-qc[c] for c in range(2)) for z in q]
    d=tuple(point[c]-pc[c] for c in range(2))
    if model=='affine':
        G=[[sum(w*z[i]*z[j] for w,z in zip(weights,u)) for j in range(2)] for i in range(2)]
        B=[[sum(w*z[i]*t[j] for w,z,t in zip(weights,v,u)) for j in range(2)] for i in range(2)]
        z=solve(G,d)
        return tuple(R(qc[i])+sum((B[i][j]*z[j] for j in range(2)),R(0)) for i in range(2)),True
    a=sum(w*(x[0]*y[0]+x[1]*y[1]) for w,x,y in zip(weights,u,v))
    b=sum(w*(x[0]*y[1]-x[1]*y[0]) for w,x,y in zip(weights,u,v))
    if model=='rigid':
        if a==0 and b==0: return (R(0),R(0)),False
        den=sqrt(a*a+b*b)
    else: den=R(sum(w*(x[0]**2+x[1]**2) for w,x in zip(weights,u)))
    return (R(qc[0])+(a*d[0]-b*d[1])/den,R(qc[1])+(b*d[0]+a*d[1])/den),True


def _u(a,b):
    d2=sum((x-y)**2 for x,y in zip(a,b))
    return R(0) if not d2 else d2*log(d2)/2


def tps(target,source,point,*,regularization=0):
    """TPS U(r)=r^2 log(r), lambda>=0. Whole expression has one final RN.

    A proved affine data set uses its unique affine solution (all radial weights
    zero), including lambda>0. General small data use exact expression solve;
    interval ambiguity raises OracleUnresolved rather than a double solution.
    """
    p,q=_controls(target,source); point=tuple(map(F,point)); lam=F(regularization)
    if lam<0: raise ValueError('negative TPS regularization')
    n=len(p)
    if n>8: raise ValueError('offline TPS proof limit is eight handles')
    # Find a noncollinear triplet for an exact affine-reproduction witness.
    tri=None
    for i in range(1,n):
        for j in range(i+1,n):
            det=(p[i][0]-p[0][0])*(p[j][1]-p[0][1])-(p[j][0]-p[0][0])*(p[i][1]-p[0][1])
            if det: tri=(0,i,j); break
        if tri: break
    affine=[solve([[1,*p[i]] for i in tri],[q[i][c] for i in tri]) for c in range(2)]
    if all(compare(sum((coef[k]*v for k,v in enumerate((1,*pp))),R(0)),qq[c])==0
           for pp,qq in zip(p,q) for c,coef in enumerate(affine)):
        return tuple(sum((coef[k]*v for k,v in enumerate((1,*point))),R(0)) for coef in affine)
    if lam==0 and point in p: return tuple(map(R,q[p.index(point)]))
    import sympy as sp
    from real_oracle import symbolic_real
    def sq(v): return sp.Rational(v.numerator,v.denominator)
    def radial(a,b):
        d2=sum((x-y)**2 for x,y in zip(a,b))
        return sp.S.Zero if d2==0 else sq(d2)*sp.log(sq(d2))/2
    A=[]
    for i in range(n):
        A.append([radial(p[i],p[j])+(sq(lam) if i==j else 0) for j in range(n)]+[1,*map(sq,p[i])])
    A += [[1]*n+[0]*3,[sq(v[0]) for v in p]+[0]*3,[sq(v[1]) for v in p]+[0]*3]
    basis=sp.Matrix([[radial(point,v) for v in p]+[1,*map(sq,point)]])
    rhs=sp.Matrix([[sq(v[0]),sq(v[1])] for v in q]+[[0,0]]*3)
    # Exact symbolic field elimination, not a double-valued linear solve.
    solution=sp.Matrix(A).inv(method='DM')*rhs
    out=basis*solution
    return tuple(symbolic_real(sp.cancel(v)) for v in out)


def brush_gain(p,*,strength,freeze,center_value=None,radius=None):
    s=F(strength)
    if not 0<=s<=1: raise ValueError('strength outside [0,1]')
    if s==0: return F(0) # Other controls are not demanded by this branch.
    f=F(freeze)
    if not 0<=f<=1: raise ValueError('freeze outside [0,1]')
    if f==1: return F(0)
    if center_value is None or radius is None: raise ValueError('missing active brush controls')
    r=F(radius)
    if r<=0: raise ValueError('nonpositive brush radius')
    d2=sum((F(x)-F(c))**2 for x,c in zip(p,center_value))
    if d2>=r*r: return F(0)
    return s*(1-f)*(1-d2/(r*r))**2


def brush_pullback(p,g,*,kind,center_value=(0,0),delta=None,angle_degree=None):
    p=tuple(map(F,p)); g=F(g)
    if g==0: return p
    if kind=='push':
        if delta is None: raise ValueError('missing push delta')
        out=tuple(R(x-g*F(d)) for x,d in zip(p,delta))
    elif kind in ('pucker','bloat'):
        factor=1+g if kind=='pucker' else 1-g/2
        out=tuple(R(F(c)+factor*(x-F(c))) for x,c in zip(p,center_value))
    elif kind=='twirl':
        if angle_degree is None: raise ValueError('missing twirl angle')
        a=-g*F(angle_degree)/180; c,s=cospi(a),sinpi(a)
        d=tuple(p[i]-F(center_value[i]) for i in range(2))
        out=(F(center_value[0])+c*d[0]-s*d[1],F(center_value[1])+s*d[0]+c*d[1])
    else: raise ValueError('unknown brush kind')
    return tuple(stored(v,'Float64') for v in out) # Reference transport stores the brush coordinate in Float64.


def reconstruct_values(old_bits,reference_bits,g,*,dtype='Float64'):
    g=F(g)
    if not 0<=g<=1: raise ValueError('reconstruction gain')
    if g==0: return tuple(old_bits)
    if g==1: return tuple(reference_bits)
    return tuple(bits((1-g)*exact(a,dtype)+g*exact(b,dtype),dtype) for a,b in zip(old_bits,reference_bits))


def ordered_stamps(field_bits,valid,stamps,*,origin=(0,0),dtype='Float64'):
    """Explicit ordered-stage map publication; NOT an event/pressure authoring API."""
    from sampling_oracle import sample,axis_taps
    h,w=len(field_bits),len(field_bits[0]); current=field_bits; current_valid=valid
    for stamp in stamps:
        out=[]; out_valid=[]
        for y in range(h):
            row=[]; vr=[]
            for x in range(w):
                p=center(x,y,origin)
                freeze=stamp.get('freeze',0)
                if isinstance(freeze,list): freeze=freeze[y][x]
                g=brush_gain(p,strength=stamp['strength'],freeze=freeze,
                             center_value=stamp.get('center'),radius=stamp.get('radius'))
                if g==0:
                    row.append(list(current[y][x]) if current_valid[y][x] else [0,0]); vr.append(current_valid[y][x]); continue
                if stamp['kind']=='reconstruct':
                    ref=stamp['reference']; rv=stamp['reference_valid']
                    ok=bool(rv[y][x] and (g==1 or current_valid[y][x]))
                    row.append(list(reconstruct_values(current[y][x] if g!=1 else None,ref[y][x],g,dtype=dtype)) if ok else [0,0])
                    vr.append(int(ok)); continue
                B=brush_pullback(p,g,kind=stamp['kind'],center_value=stamp['center'],delta=stamp.get('delta'),angle_degree=stamp.get('angle_degree'))
                tx,ty=B[0]-origin[0]-F(1,2),B[1]-origin[1]-F(1,2)
                ok=0<=tx<=w-1 and 0<=ty<=h-1
                if ok:
                    support=[(yy,xx) for yy,wy in axis_taps(ty) for xx,wx in axis_taps(tx) if sign(wx*wy)]
                    ok=all(current_valid[yy][xx] for yy,xx in support)
                row.append(sample(current,*B,dtype=dtype,origin=origin)[0] if ok else [0,0]); vr.append(int(ok))
            out.append(row); out_valid.append(vr)
        current,current_valid=out,out_valid
    return current,current_valid
