"""GEO-15C,D exact Jacobian and base-level Gaussian EWA reference."""
from __future__ import annotations
from fractions import Fraction as F
from real_oracle import R,sqrt,exp,compare,sign,floor_real,bits,OracleUnresolved
from sampling_oracle import boundary_index,weighted_raw


def estimate_map_jacobian(field,x,y,valid=None,*,dtype='Float64'):
    h,w=len(field),len(field[0])
    if not 0<=x<w or not 0<=y<h: raise ValueError('query outside map')
    def stencil(i,n):
        if n==1: return []
        if i==0: return [(0,F(-1)),(1,F(1))]
        if i==n-1: return [(n-2,F(-1)),(n-1,F(1))]
        return [(i-1,F(-1,2)),(i+1,F(1,2))]
    sx,sy=stencil(x,w),stencil(y,h)
    support=set([(y,j) for j,_ in sx]+[(i,x) for i,_ in sy])
    if valid is not None and any(valid[j][i]!=1 for j,i in support):
        return {'jacobian_bits':((0,0),(0,0)),'valid':0,'support':sorted(support)}
    J=tuple((sum((ww*F(field[y][j][c]) for j,ww in sx),F(0)),
             sum((ww*F(field[i][x][c]) for i,ww in sy),F(0))) for c in range(2))
    return {'jacobian_bits':tuple(tuple(bits(v,dtype) for v in row) for row in J),
            'valid':1,'support':sorted(support)}


def _max(a,b): return R(a) if compare(a,b)>=0 else R(b)


def ellipse_covariance(J,max_anisotropy=8):
    if len(J)!=2 or any(len(row)!=2 for row in J): raise ValueError('Jacobian shape must be 2x2')
    j=[[F(v) for v in row] for row in J]; A=F(max_anisotropy)
    if A<1: raise ValueError('max_anisotropy must be >=1')
    g00=sum(v*v for v in j[0]); g11=sum(v*v for v in j[1]); g01=sum(a*b for a,b in zip(j[0],j[1]))
    delta=sqrt((g00-g11)**2+4*g01*g01)
    l1=(g00+g11+delta)/2; l2=(g00+g11-delta)/2
    a2=_max(1,l1); b2=_max(_max(1,l2),a2/(A*A))
    if compare(a2,b2)==0:
        C=((a2,R(0)),(R(0),a2))
    elif compare(a2,l1)==0 and compare(b2,l2)==0:
        C=((R(g00),R(g01)),(R(g01),R(g11)))
    else:
        factor=(a2-b2)/delta
        C=((b2+factor*(g00-l2),factor*g01),(factor*g01,b2+factor*(g11-l2)))
    return C,a2,b2


def ewa_taps(point,J,*,origin=(0,0),max_anisotropy=8,max_candidates=100000):
    x,y=map(F,point); C,a2,b2=ellipse_covariance(J,max_anisotropy)
    cx,cy=R(x-origin[0]-F(1,2)),R(y-origin[1]-F(1,2))
    rx,ry=sqrt(C[0][0]),sqrt(C[1][1])
    left,right=floor_real(cx-rx),floor_real(cx+rx)
    top,bottom=floor_real(cy-ry),floor_real(cy+ry)
    if (right-left+1)*(bottom-top+1)>max_candidates: raise OracleUnresolved('offline EWA candidate budget')
    det=C[0][0]*C[1][1]-C[0][1]*C[1][0]
    if sign(det)<=0: raise ValueError('nonpositive ellipse determinant')
    taps=[]
    for yy in range(top,bottom+1):
        for xx in range(left,right+1):
            dx,dy=R(xx)-cx,R(yy)-cy
            r2=(C[1][1]*dx*dx-2*C[0][1]*dx*dy+C[0][0]*dy*dy)/det
            if compare(r2,1)>=0: continue
            weight=exp(-2*r2)-exp(-2)
            taps.append((yy,xx,weight))
    if not taps: raise AssertionError('unit-or-larger ellipse must have positive support')
    if len(taps)==1:
        taps=[(taps[0][0],taps[0][1],R(1))]
    else:
        total=sum((w for _,_,w in taps),R(0))
        taps=[(yy,xx,ww/total) for yy,xx,ww in taps]
    return taps,{'covariance':C,'major_squared':a2,'minor_squared':b2,'candidate_count':(right-left+1)*(bottom-top+1)}


def sample_ewa(image,point,J,*,dtype='Float64',origin=(0,0),max_anisotropy=8,border='clamp',
               border_value=None,boundary_x=None,boundary_y=None,map_valid=1,jacobian_valid=1,
               invalid_value=None,max_candidates=100000):
    if map_valid not in (0,1) or jacobian_valid not in (0,1): raise ValueError('valid mask code')
    if not map_valid or not jacobian_valid:
        if invalid_value is None: raise ValueError('invalid-fill required')
        return {'values':list(invalid_value),'valid':0,'in_bounds':False,'support':[]}
    h,w,c=len(image),len(image[0]),len(image[0][0])
    bx=border if boundary_x is None else boundary_x
    by=border if boundary_y is None else boundary_y
    if 'constant' in (bx,by) and (border_value is None or len(border_value)!=c):
        raise ValueError('explicit border value required')
    taps,detail=ewa_taps(point,J,origin=origin,max_anisotropy=max_anisotropy,max_candidates=max_candidates)
    gathered=[]; inside=True
    for y,x,ww in taps:
        inside &= 0<=x<w and 0<=y<h
        xx,yy=boundary_index(x,w,bx),boundary_index(y,h,by)
        pixel=border_value if xx is None or yy is None else image[yy][xx]
        gathered.append((y,x,ww,pixel))
    values=[weighted_raw([(y,x,ww,p[k]) for y,x,ww,p in gathered],dtype) for k in range(c)]
    return {'values':values,'valid':1,'in_bounds':inside,'support':[(y,x) for y,x,_ in taps],
            'candidate_count':detail['candidate_count']}
