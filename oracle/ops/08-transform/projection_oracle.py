"""PRJ-01..05,07 and GEO-12,14 independent projection/chart references.

Coordinates are pixel-boundary coordinates, +Y down. Returned Real objects
retain the complete formula; publish() stores the reference in a requested IEEE format.
Some exact transcendental boundary identities require an analytic witness and
may raise OracleUnresolved, never get accepted using a numeric epsilon.
"""
from __future__ import annotations
from fractions import Fraction as F
from real_oracle import R, sqrt, sin, cos, atan2, pi, log, exp, sinpi, cospi, sign, compare, floor_real, bits, stored
from ieee import exact, classify

MODELS=('perspective','stereographic','equidistant','equisolid','orthographic')
FACE_AXES=(
    ((1,0,0),(0,0,-1),(0,1,0)),
    ((-1,0,0),(0,0,1),(0,1,0)),
    ((0,1,0),(1,0,0),(0,0,-1)),
    ((0,-1,0),(1,0,0),(0,0,1)),
    ((0,0,1),(1,0,0),(0,1,0)),
    ((0,0,-1),(-1,0,0),(0,1,0)),
)


def _k(K):
    if len(K)!=5: raise ValueError('K must be [fx,fy,cx,cy,skew]')
    K=tuple(map(F,K))
    if min(K[:2])<=0: raise ValueError('positive focal lengths required')
    return K


def _direction(q):
    if len(q)!=3: raise ValueError('3D direction required')
    q=tuple(map(F,q))
    if not any(q): raise ValueError('zero direction')
    return q


def _domain(model,maximum):
    maximum=F(maximum)
    if model not in MODELS: raise ValueError('ideal projection model')
    if maximum<=0: raise ValueError('positive maximum off-axis angle required')
    if model=='orthographic': ok=maximum<=90
    else: ok=maximum<(90 if model=='perspective' else 180)
    if not ok: raise ValueError('off-axis bound outside model domain')
    return maximum


def apply_k(xy,K):
    fx,fy,cx,cy,s=_k(K); x,y=xy
    return fx*(R(x)+s*R(y))+cx,fy*R(y)+cy


def undo_k(uv,K):
    fx,fy,cx,cy,s=_k(K); u,v=map(F,uv)
    y=(v-cy)/fy; x=(u-cx)/fx-s*y
    return x,y


def radius_max(model,theta_max_degree):
    d=_domain(model,theta_max_degree)
    if model=='perspective': return sinpi(d/180)/cospi(d/180)
    if model=='stereographic': return 2*sinpi(d/360)/cospi(d/360)
    if model=='equidistant': return pi()*d/180
    if model=='equisolid': return 2*sinpi(d/360)
    return sinpi(d/180)


def project_ideal(q,K,*,model,theta_max_degree):
    q=_direction(q); _k(K); d=_domain(model,theta_max_degree)
    x,y,z=q; n=sqrt(x*x+y*y+z*z); h=sqrt(x*x+y*y)
    if compare(R(z),n*cospi(d/180))<0: return (R(0),R(0)),False
    if x==0 and y==0: return apply_k((0,0),K),True
    if model=='perspective': xy=R(x)/z,R(y)/z
    elif model=='stereographic': xy=2*x/(n+z),2*y/(n+z)
    elif model=='equidistant':
        theta=atan2(h,z); xy=theta*x/h,theta*y/h
    elif model=='equisolid':
        scale=sqrt(2/(n*(n+z))); xy=x*scale,y*scale
    else: xy=R(x)/n,R(y)/n
    return apply_k(xy,K),True


def unproject_ideal(uv,K,*,model,theta_max_degree):
    d=_domain(model,theta_max_degree); x,y=undo_k(uv,K); r2=x*x+y*y; rho=sqrt(r2)
    if compare(rho,radius_max(model,d))>0: return (R(0),R(0),R(0)),False
    if r2==0: return (R(0),R(0),R(1)),True
    if model=='perspective':
        n=sqrt(1+r2); q=R(x)/n,R(y)/n,R(1)/n
    elif model=='stereographic':
        den=1+r2/4; q=R(x/den),R(y/den),R((1-r2/4)/den)
    elif model=='equidistant':
        scale=sin(rho)/rho; q=x*scale,y*scale,cos(rho)
    elif model=='equisolid':
        scale=sqrt(1-r2/4); q=x*scale,y*scale,R(1-r2/2)
    else: q=R(x),R(y),sqrt(1-r2)
    return q,True


def publish(values,dtype='Float64'):
    out=tuple(bits(v,dtype) for v in values)
    if any(classify(v,dtype)!='finite' for v in out): raise OverflowError('projection output overflow')
    return out


def _canvas(size):
    w,h=size
    if not isinstance(w,int) or not isinstance(h,int) or min(w,h)<=0: raise ValueError('positive integer canvas')
    return w,h


def _turns(y,x):
    """Exact axis landmarks; other angles are in [-1/2,1/2]."""
    sx,sy=sign(x),sign(y)
    if sy==0: return R(0) if sx>0 else R(F(-1,2))
    if sx==0: return R(F(sy,4))
    return atan2(y,x)/(2*pi())


def project_equirectangular(q,size,origin=(0,0)):
    x,y,z=_direction(q); w,h=_canvas(size)
    if x==0 and z==0:
        lon=R(0); lat=R(F(-1,4) if y>0 else F(1,4))
    else:
        lon=_turns(x,z); lat=_turns(-y,sqrt(x*x+z*z))
    return (origin[0]+w*(lon+F(1,2)),origin[1]+h*(F(1,2)-2*lat)),True


def unproject_equirectangular(uv,size,origin=(0,0)):
    w,h=_canvas(size); u=(F(uv[0])-origin[0])/w; v=(F(uv[1])-origin[1])/h
    if not 0<=v<=1: return (R(0),R(0),R(0)),False
    u=u-u//1
    lon_pi=2*u-1; lat_pi=F(1,2)-v
    cp=cospi(lat_pi)
    return (cp*sinpi(lon_pi),-sinpi(lat_pi),cp*cospi(lon_pi)),True


def _dot(a,b): return sum((R(x)*y for x,y in zip(a,b)),R(0))


def project_cubemap(q,size,origin=(0,0)):
    q=_direction(q); w,h=_canvas(size)
    if w!=h: raise ValueError('square cubemap face required')
    axis=max(range(3),key=lambda i:(abs(q[i]),-i))
    face=2*axis+int(q[axis]<0); N,U,V=FACE_AXES[face]
    den=sum(x*y for x,y in zip(q,N))
    a=sum(x*y for x,y in zip(q,U))/den; b=sum(x*y for x,y in zip(q,V))/den
    return (R(origin[0]+w*(a+1)/2),R(origin[1]+h*(b+1)/2)),face,True


def cube_plane_direction(uv,face,size,origin=(0,0)):
    w,h=_canvas(size)
    if w!=h or not isinstance(face,int) or not 0<=face<6: raise ValueError('cube descriptor/face')
    a=2*(F(uv[0])-origin[0])/w-1; b=2*(F(uv[1])-origin[1])/h-1
    N,U,V=FACE_AXES[face]
    return tuple(F(n)+a*u+b*v for n,u,v in zip(N,U,V)),a,b


def unproject_cubemap(uv,face,size,origin=(0,0)):
    q,a,b=cube_plane_direction(uv,face,size,origin)
    if not (-1<=a<=1 and -1<=b<=1): return (R(0),R(0),R(0)),False
    n=sqrt(sum(v*v for v in q))
    return tuple(R(v)/n for v in q),True


def project_dual_stereographic(q,size,origin=(0,0)):
    x,y,z=_direction(q); w,h=_canvas(size)
    face=int(z<0); n=sqrt(x*x+y*y+z*z); xx=-x if face else x; zz=-z if face else z
    a=xx/(n+zz); b=y/(n+zz)
    return (origin[0]+w*(a+1)/2,origin[1]+h*(b+1)/2),face,True


def unproject_dual_stereographic(uv,face,size,origin=(0,0)):
    w,h=_canvas(size)
    if face not in (0,1): raise ValueError('dual-stereo descriptor/face')
    a=2*(F(uv[0])-origin[0])/w-1; b=2*(F(uv[1])-origin[1])/h-1; r2=a*a+b*b
    if r2>1: return (R(0),R(0),R(0)),False
    x,y,z=2*a/(1+r2),2*b/(1+r2),(1-r2)/(1+r2)
    return tuple(map(R,(-x,y,-z) if face else (x,y,z))),True


def rotate_direction(q,quaternion):
    q=_direction(q)
    if len(quaternion)!=4: raise ValueError('quaternion shape')
    w,x,y,z=map(F,quaternion); n=w*w+x*x+y*y+z*z
    if not n: raise ValueError('zero quaternion')
    M=((w*w+x*x-y*y-z*z,2*(x*y-w*z),2*(x*z+w*y)),
       (2*(x*y+w*z),w*w-x*x+y*y-z*z,2*(y*z-w*x)),
       (2*(x*z-w*y),2*(y*z+w*x),w*w-x*x-y*y+z*z))
    return tuple(R(sum(a*b for a,b in zip(row,q))/n) for row in M)


def _unproject(uv,model,face=0):
    name=model['name']
    if name in MODELS: return unproject_ideal(uv,model['K'],model=name,theta_max_degree=model['theta_max_degree'])
    if name=='equirectangular': return unproject_equirectangular(uv,model['size'],model.get('origin',(0,0)))
    if name=='cubemap': return unproject_cubemap(uv,face,model['size'],model.get('origin',(0,0)))
    if name=='dual_stereographic': return unproject_dual_stereographic(uv,face,model['size'],model.get('origin',(0,0)))
    if name=='opencv_theta4_v1':
        from lens_oracle import unproject_theta4
        return unproject_theta4(uv,model['K'],model['coefficients'],theta_max_degree=model['theta_max_degree'])
    raise ValueError('target model')


def _project(q,model):
    name=model['name']
    if name in MODELS:
        out,ok=project_ideal(q,model['K'],model=name,theta_max_degree=model['theta_max_degree']); return out,0,ok
    if name=='equirectangular':
        out,ok=project_equirectangular(q,model['size'],model.get('origin',(0,0))); return out,0,ok
    if name=='cubemap': return project_cubemap(q,model['size'],model.get('origin',(0,0)))
    if name=='dual_stereographic': return project_dual_stereographic(q,model['size'],model.get('origin',(0,0)))
    if name=='opencv_theta4_v1':
        from lens_oracle import project_theta4
        out,ok=project_theta4(q,model['K'],model['coefficients'],theta_max_degree=model['theta_max_degree']); return out,0,ok
    raise ValueError('source model')


def reproject(uv,target,source,quaternion,*,target_face=0,dtype='Float64'):
    q,ok=_unproject(uv,target,target_face)
    if not ok: return (0,0),-1,False
    q=tuple(exact(v) for v in publish(q,'Float64'))
    q=tuple(exact(v) for v in publish(rotate_direction(q,quaternion),'Float64'))
    uv,face,ok=_project(q,source)
    return publish(uv,dtype) if ok else (0,0),face if ok else -1,ok


def make_polar_point(uv_fraction,center,radial_bounds,theta0_degree=0,*,logarithmic=False):
    u,v=map(F,uv_fraction); rmin,rmax=map(F,radial_bounds)
    if not 0<=rmin<rmax or (logarithmic and rmin==0): raise ValueError('radial bounds')
    if not 0<=u<=1: raise ValueError('radial fraction outside target canvas')
    r=rmin*exp(u*log(rmax/rmin)) if logarithmic else R(rmin+u*(rmax-rmin))
    a=F(theta0_degree)/180+2*v
    return (F(center[0])+r*cospi(a),F(center[1])+r*sinpi(a)),True


def make_unpolar_point(point,center,radial_bounds,polar_size,theta0_degree=0,*,origin=(0,0),logarithmic=False):
    rmin,rmax=map(F,radial_bounds); w,h=_canvas(polar_size)
    if not 0<=rmin<rmax or (logarithmic and rmin==0): raise ValueError('radial bounds')
    dx,dy=(F(v)-F(c) for v,c in zip(point,center)); r=sqrt(dx*dx+dy*dy)
    if compare(r,rmin)<0 or compare(r,rmax)>0: return (R(0),R(0)),False
    if dx==dy==0:
        if logarithmic: return (R(0),R(0)),False
        v=R(0)
    else:
        v=_turns(dy,dx)-F(theta0_degree)/360; v=v-floor_real(v)
    u=log(r/rmin)/log(rmax/rmin) if logarithmic else (r-rmin)/(rmax-rmin)
    return (origin[0]+w*u,origin[1]+h*v),True


def sample_chart(faces,uv,face,*,chart,dtype='Float64',kernel='linear',origin=(0,0),
                 map_valid=1,invalid_value=None):
    """Raw chart sampling with explicit validity and unextended-support observation."""
    from sampling_oracle import axis_taps,boundary_index,weighted_raw
    if map_valid not in (0,1): raise ValueError('valid mask')
    def invalid():
        if invalid_value is None: raise ValueError('invalid-fill required for an invalid query')
        return {'values':list(invalid_value),'valid':0,'in_bounds':False}
    if not map_valid: return invalid()
    if kernel not in ('nearest','linear'): raise ValueError('chart kernel')
    if chart=='dual_stereographic' and kernel!='nearest': raise ValueError('dual chart uses nearest')
    if chart not in ('cubemap','equirectangular','dual_stereographic'): raise ValueError('chart')
    expected=6 if chart=='cubemap' else 2 if chart=='dual_stereographic' else 1
    if len(faces)!=expected or not 0<=face<expected: raise ValueError('chart faces')
    image=faces[face]; h,w=len(image),len(image[0]); c=len(image[0][0])
    if chart=='cubemap' and w!=h: raise ValueError('square cubemap face required')
    for f in faces:
        if len(f)!=h or any(len(row)!=w for row in f): raise ValueError('face shape mismatch')
    if chart=='dual_stereographic' and not unproject_dual_stereographic(uv,face,(w,h),origin)[1]:
        return invalid()
    xt=axis_taps(F(uv[0])-origin[0]-F(1,2),kernel)
    yt=axis_taps(F(uv[1])-origin[1]-F(1,2),kernel)
    taps=[]; inside=True
    for y,wy in yt:
        for x,wx in xt:
            weight=wx*wy
            if sign(weight)==0: continue
            inside &= 0<=x<w and 0<=y<h
            if chart=='equirectangular':
                pixel=faces[0][boundary_index(y,h,'clamp')][boundary_index(x,w,'wrap')]
            elif chart=='dual_stereographic':
                tap=(origin[0]+x+F(1,2),origin[1]+y+F(1,2))
                if not (0<=x<w and 0<=y<h) or not unproject_dual_stereographic(tap,face,(w,h),origin)[1]:
                    return invalid()
                pixel=image[y][x]
            elif 0<=x<w and 0<=y<h:
                pixel=image[y][x]
            else:
                ray,_,_=cube_plane_direction((origin[0]+x+F(1,2),origin[1]+y+F(1,2)),face,(w,h),origin)
                target,nextface,_=project_cubemap(ray,(w,h),origin)
                nx=max(0,min(w-1,floor_real(target[0]-origin[0])))
                ny=max(0,min(h-1,floor_real(target[1]-origin[1])))
                pixel=faces[nextface][ny][nx]
            taps.append((y,x,weight,pixel))
    values=[weighted_raw([(y,x,ww,p[k]) for y,x,ww,p in taps],dtype) for k in range(c)]
    return {'values':values,'valid':1,'in_bounds':inside}
