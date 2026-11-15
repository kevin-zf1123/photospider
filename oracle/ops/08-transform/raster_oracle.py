"""PRJ-08 independent nearest-surface ray/sample reference. No BVH, GPU or native ABI claims."""
from __future__ import annotations
from fractions import Fraction as F
from geometry_oracle import solve
from projection_oracle import _direction,_unproject,publish
from real_oracle import R,rational,sqrt,log,bits
from ieee import exact
from sampling_oracle import weighted_raw


def cross(a,b): return (a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0])
def sub(a,b): return tuple(x-y for x,y in zip(a,b))
def dot(a,b): return sum((x*y for x,y in zip(a,b)),F(0))


def _nearfar(near_far):
    if len(near_far)!=2: raise ValueError('near_far shape')
    n,f=map(F,near_far)
    if not 0<n<f: raise ValueError('0 < near < far required')
    return n,f


def raster_sample(vertices,triangles,ray,attributes=None,*,near_far=(F(1,100),100),
                  triangle_count=None,cull='none',dtype='Float64',channels=1,need_attributes=True):
    q=_direction(ray); near,far=_nearfar(near_far)
    if cull not in ('none','back','front'): raise ValueError('cull')
    if len(vertices)<3 or len(triangles)<1: raise ValueError('positive mesh capacities required')
    count=len(triangles) if triangle_count is None else triangle_count
    if not isinstance(count,int) or not 0<=count<=len(triangles): raise ValueError('triangle_count')
    active=triangles[:count]; read_vertices=set()
    for tri in active:
        if len(tri)!=3 or any(not isinstance(i,int) or not 0<=i<len(vertices) for i in tri): raise ValueError('triangle index')
        read_vertices.update(tri)
    V={i:tuple(map(F,vertices[i])) for i in read_vertices}
    if any(len(v)!=3 for v in V.values()): raise ValueError('vertex shape')
    winner=None; q2=dot(q,q)
    for index,tri in enumerate(active):
        a,b,c=(V[i] for i in tri); e1,e2=sub(b,a),sub(c,a); normal=cross(e1,e2); facing=dot(normal,q)
        if normal==(0,0,0) or facing==0: continue
        if cull=='back' and facing>0: continue
        if cull=='front' and facing<0: continue
        matrix=[[e1[i],e2[i],-q[i]] for i in range(3)]
        u,v,t=[rational(z) for z in solve(matrix,[-z for z in a])]
        if min(u,v)<0 or u+v>1 or t<=0: continue
        rho2=t*t*q2
        if not near*near<=rho2<=far*far: continue
        key=(t,index)
        if winner is None or key<winner[0]: winner=(key,tri,(1-u-v,u,v),rho2)
    if winner is None:
        return {'samples':[0]*channels if need_attributes else None,'depth':0,'hit':0,'triangle_id':-1,
                'barycentric':(0,0,0),'attribute_reads':[],'geometry_vertex_reads':sorted(read_vertices)}
    (t,index),tri,bary,rho2=winner; reads=[]; values=None
    if need_attributes:
        if attributes is None: raise ValueError('attributes required for samples observation')
        values=[]
        for channel in range(channels):
            taps=[]
            for local,(i,w) in enumerate(zip(tri,bary)):
                if w==0: continue
                reads.append((i,channel)); taps.append((0,local,R(w),attributes[i][channel]))
            values.append(weighted_raw(taps,dtype))
    return {'samples':values,'depth':bits(sqrt(rho2),'Float64'),'hit':1,'triangle_id':index,
            'barycentric':tuple(bits(v,'Float64') for v in bary),'attribute_reads':sorted(set(reads)),
            'geometry_vertex_reads':sorted(read_vertices)}


def rasterize_canvas(vertices,triangles,attributes,camera,size,*,origin=(0,0),sample_grid=1,
                     near_far=(F(1,100),100),dtype='Float64',channels=1,triangle_count=None,cull='none',target_face=0):
    w,h=size
    if min(w,h)<=0 or sample_grid not in (1,2,4,8): raise ValueError('canvas/sample_grid')
    if w*h*sample_grid**2>4096: raise ValueError('offline canvas sample limit')
    result=[]
    for y in range(h):
        row=[]
        for x in range(w):
            samples=[]
            for sy in range(sample_grid):
                for sx in range(sample_grid):
                    uv=(origin[0]+x+F(2*sx+1,2*sample_grid),origin[1]+y+F(2*sy+1,2*sample_grid))
                    q,valid=_unproject(uv,camera,target_face)
                    if not valid:
                        samples.append({'samples':[0]*channels,'depth':0,'hit':0,'triangle_id':-1,'barycentric':(0,0,0)})
                    else:
                        stored_ray=tuple(exact(v) for v in publish(q,'Float64'))
                        samples.append(raster_sample(vertices,triangles,stored_ray,attributes,near_far=near_far,
                                        triangle_count=triangle_count,cull=cull,dtype=dtype,channels=channels))
            row.append(samples)
        result.append(row)
    return result


def resolve_raw_samples(samples,hit,background,*,dtype='Float64'):
    """Equal-weight raw selection and averaging; coverage depends only on hit."""
    S=len(hit)
    if S not in (1,4,16,64) or any(h not in (0,1) for h in hit):
        raise ValueError('sample grid/hit descriptor')
    count=sum(hit)
    if not count:
        return {'values':list(background),'coverage':bits(0,dtype),'background_read':True}
    first=next(i for i,h in enumerate(hit) if h)
    channels=len(samples[first])
    values=[]
    for c in range(channels):
        taps=[(0,i,R(F(1,S)),samples[i][c] if h else background[c]) for i,h in enumerate(hit)]
        values.append(weighted_raw(taps,dtype))
    return {'values':values,'coverage':bits(F(count,S),dtype),'background_read':count<S}


def encode_radial_log_depth(depth,hit,near_far,*,dtype='Float64'):
    near,far=_nearfar(near_far)
    if hit not in (0,1): raise ValueError('hit mask code')
    if hit==0: return 0,False
    rho=F(depth)
    if not near<=rho<=far: raise ValueError('depth outside radial near/far')
    value=R(-1) if rho==near else R(1) if rho==far else R(0) if rho*rho==near*far else 2*log(rho/near)/log(far/near)-1
    return bits(value,dtype),True
