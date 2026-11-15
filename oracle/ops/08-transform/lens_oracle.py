"""GEO-13 and PRJ-06: exact lens formulas, radial global inverses, theta4.

Brown forward supports all specified radial/tangential coefficients. The
independent Brown inverse solver covers arbitrary *radial* brown5/rational8
models on a rectangle, with exact denominator-domain and global root isolation.
A nonzero tangential inverse is explicitly OracleUnresolved; it is not silently
replaced by a local Newton root or treated as invalid geometry.
"""
from __future__ import annotations
from fractions import Fraction as F
import sympy as sp
from real_oracle import Real,R,sqrt,sin,cos,atan2,pi,cospi,sign,compare,bits,OracleUnresolved
from projection_oracle import _k,_direction,apply_k,undo_k
from inverse_oracle import Q


def polynomial_roots(coefficients):
    """All distinct real roots with certified rational isolating intervals.

    The square-free polynomial used for bisection has simple roots, while the
    original multiplicity is retained for singularity decisions.
    """
    z=sp.Symbol('z'); p=sp.Poly.from_list([Q(v) for v in coefficients],z)
    if p.is_zero: raise ValueError('identically zero polynomial has a continuum of roots')
    if p.degree()==0: return []
    sq=p.sqf_part(); coeff=tuple(F(v) for v in sq.all_coeffs())
    out=[]
    for (lohi,multiplicity) in p.intervals(eps=sp.Rational(1,2**24)):
        lo,hi=map(F,lohi)
        value=R(lo) if lo==hi else Real('polyroot',(coeff,lo,hi))
        if lo!=hi and sq.count_roots(Q(lo),Q(hi))!=1: raise OracleUnresolved('unverified algebraic isolator')
        out.append({'value':value,'multiplicity':multiplicity,'interval':(lo,hi)})
    return out


def _lens(coefficients,model):
    expected=5 if model=='brown5' else 8 if model=='opencv_rational8' else 0
    if len(coefficients)!=expected or expected==0: raise ValueError('lens model/coefficient shape')
    c=list(map(F,coefficients))
    if expected==5: c += [F(0)]*3
    return tuple(c)


def _rectangle(domain):
    if len(domain)!=4: raise ValueError('domain=[xmin,xmax,ymin,ymax]')
    a,b,c,d=map(F,domain)
    if not a<b or not c<d: raise ValueError('strictly increasing rectangle required')
    return a,b,c,d


def brown_forward(point,coefficients,*,model='brown5',domain=(-2,2,-2,2)):
    k1,k2,p1,p2,k3,k4,k5,k6=_lens(coefficients,model)
    xmin,xmax,ymin,ymax=_rectangle(domain); x,y=map(F,point)
    if not (xmin<=x<=xmax and ymin<=y<=ymax): return (R(0),R(0)),False
    s=x*x+y*y; N=1+k1*s+k2*s*s+k3*s**3; D=1+k4*s+k5*s*s+k6*s**3
    if not D: return (R(0),R(0)),False
    L=N/D
    return (R(x*L+2*p1*x*y+p2*(s+2*x*x)),R(y*L+p1*(s+2*y*y)+2*p2*x*y)),True


def _radial_range(rectangle):
    a,b,c,d=rectangle
    def min_sq(x,y): return F(0) if x<=0<=y else min(x*x,y*y)
    return min_sq(a,b)+min_sq(c,d),max(a*a,b*b)+max(c*c,d*d)


def _pole_free(c,rectangle):
    _,_,_,_,_,k4,k5,k6=c
    lo,hi=_radial_range(rectangle)
    z=sp.Symbol('z'); D=sp.Poly(Q(k6)*z**3+Q(k5)*z*z+Q(k4)*z+1,z)
    if D.eval(Q(lo))==0 or D.eval(Q(hi))==0 or D.count_roots(Q(lo),Q(hi)):
        raise ValueError('lens search domain contains a rational denominator pole')


def brown_inverse_radial(query,coefficients,*,model='brown5',domain=(-2,2,-2,2),orientation='positive',dtype='Float64'):
    c=_lens(coefficients,model); rectangle=_rectangle(domain); _pole_free(c,rectangle)
    if orientation not in ('positive','any_nonzero'): raise ValueError('orientation')
    k1,k2,p1,p2,k3,k4,k5,k6=c
    if p1 or p2: raise OracleUnresolved('general tangential Brown inverse is a specified but unimplemented offline proof path')
    dx,dy=map(F,query); d2=dx*dx+dy*dy; a,b,l,r=rectangle
    z=sp.Symbol('z'); roots=[]; continuum=False
    def inside(p): return compare(p[0],a)>=0 and compare(p[0],b)<=0 and compare(p[1],l)>=0 and compare(p[1],r)<=0
    if d2==0:
        if a<=0<=b and l<=0<=r: roots.append(((R(0),R(0)),R(1)))
        smin,smax=_radial_range(rectangle)
        for root in polynomial_roots((k3,k2,k1,1)):
            s=root['value']
            if compare(s,0)<=0 or compare(s,smin)<0 or compare(s,smax)>0: continue
            if compare(s,smin)==0:
                nearest=(max(a,min(b,F(0))),max(l,min(r,F(0))))
                roots.append((tuple(map(R,nearest)),R(0)))
            elif compare(s,smax)==0:
                for pt in set(((a,l),(a,r),(b,l),(b,r))):
                    if pt[0]**2+pt[1]**2==smax: roots.append((tuple(map(R,pt)),R(0)))
            else: continuum=True
    else:
        # v=t*d. Include negative t: a sign-flipped branch is still a geometric root.
        N=1+Q(k1*d2)*z*z+Q(k2*d2*d2)*z**4+Q(k3*d2**3)*z**6
        D=1+Q(k4*d2)*z*z+Q(k5*d2*d2)*z**4+Q(k6*d2**3)*z**6
        polynomial=sp.Poly(z*N-D,z)
        for root in polynomial_roots(polynomial.all_coeffs()):
            t=root['value']; point=(t*dx,t*dy)
            if not inside(point): continue
            s=t*t*d2
            nn=1+k1*s+k2*s*s+k3*s**3; dd=1+k4*s+k5*s*s+k6*s**3
            L=nn/dd
            deriv=((k1+2*k2*s+3*k3*s*s)*dd-nn*(k4+2*k5*s+3*k6*s*s))/(dd*dd)
            det=R(0) if root['multiplicity']>1 else L*(L+2*s*deriv)
            roots.append((point,det))
    # Origin/corner roots above are distinct by construction; nonzero query t roots are distinct.
    reason=2 if continuum or len(roots)>1 else 1 if not roots else 0
    if reason==0:
        determinant=sign(roots[0][1])
        if determinant==0 or (orientation=='positive' and determinant<0): reason=3
    return {'map_bits':tuple(bits(v,dtype) for v in roots[0][0]) if reason==0 else (0,0),
            'valid':int(reason==0),'reason':reason,'distinct_roots':len(roots),'continuum':continuum,
            'proof':'exact radial reduction + all-real polynomial isolation + closed-rectangle tests'}


def validate_theta4(coefficients,theta_max_degree):
    if len(coefficients)!=4: raise ValueError('theta4 requires four coefficients')
    c=tuple(map(F,coefficients)); d=F(theta_max_degree)
    if not 0<d<90: raise ValueError('opencv_theta4_v1 off-axis angle must be in (0,90)')
    smax=(pi()*d/180)**2
    # g'(theta), interpreted as a polynomial in s=theta^2.
    derivative=(9*c[3],7*c[2],5*c[1],3*c[0],F(1))
    for root in polynomial_roots(derivative):
        s=root['value']
        if compare(s,0)>=0 and compare(s,smax)<=0:
            raise ValueError('theta4 derivative is not strictly positive on the whole declared domain')
    return c


def theta4_radius(theta,c):
    theta=R(theta); s=theta*theta
    return theta*(1+c[0]*s+c[1]*s*s+c[2]*s**3+c[3]*s**4)


def project_theta4(q,K,coefficients,*,theta_max_degree):
    c=validate_theta4(coefficients,theta_max_degree); x,y,z=_direction(q); _k(K)
    h=sqrt(x*x+y*y); n=sqrt(x*x+y*y+z*z)
    if compare(R(z),n*cospi(F(theta_max_degree)/180))<0: return (R(0),R(0)),False
    if x==0 and y==0: return apply_k((0,0),K),True
    theta=atan2(h,z); g=theta4_radius(theta,c)
    return apply_k((g*x/h,g*y/h),K),True


def unproject_theta4(uv,K,coefficients,*,theta_max_degree):
    c=validate_theta4(coefficients,theta_max_degree); x,y=undo_k(uv,K); r2=x*x+y*y
    if r2==0: return (R(0),R(0),R(1)),True
    rho=sqrt(r2); maximum=pi()*F(theta_max_degree)/180
    if compare(rho,theta4_radius(maximum,c))>0: return (R(0),R(0),R(0)),False
    if not any(c): theta=rho
    else:
        z=sp.Symbol('z'); g=z*(1+Q(c[0])*z*z+Q(c[1])*z**4+Q(c[2])*z**6+Q(c[3])*z**8)
        p=sp.Poly(g*g-Q(r2),z)
        candidates=[root['value'] for root in polynomial_roots(p.all_coeffs())
                    if compare(root['value'],0)>0 and compare(root['value'],maximum)<=0]
        if len(candidates)!=1: raise OracleUnresolved('theta4 certified monotonic domain did not isolate exactly one root')
        theta=candidates[0]
    scale=sin(theta)/rho
    return (x*scale,y*scale,cos(theta)),True
