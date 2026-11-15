"""Deterministic analytic, bit-pattern, domain and dependency-guard fixtures.

These are NOT native conformance tests. @covers records mathematical fixture
associations only; this suite checks the independent oracle, not production kernels.
"""
from __future__ import annotations
from fractions import Fraction as F
import ctypes as C
import math
import random
import struct
import unittest
import ieee as fp
import real_oracle as real
import geometry_oracle as geo
import sampling_oracle as sampling
import inverse_oracle as inv
import deformation_oracle as deform
import projection_oracle as prj
import lens_oracle as lens
import footprint_oracle as footprint
import raster_oracle as raster

SEEDED_CASES={'ieee_roundtrip':0,'mpfr_rounding_crosscheck':0,'permutation_roundtrip':0}


def covers(*ids):
    def decorate(fn):
        fn.covers=ids
        return fn
    return decorate


class Poison:
    def __getitem__(self,key): raise AssertionError('forbidden payload read')
    def __iter__(self): raise AssertionError('forbidden payload iteration')
    def __len__(self): raise AssertionError('forbidden payload length read')
    def __float__(self): raise AssertionError('forbidden payload float conversion')




def image(rows,dtype='Float64'):
    return [[[fp.round_bits(F(v),dtype) for v in pixel] for pixel in row] for row in rows]


def scalar_image(rows,dtype='Float64'):
    return image([[[v] for v in row] for row in rows],dtype)


def real_values(values,dtype='Float64'):
    return tuple(real.bits(v,dtype) for v in values)


class Base(unittest.TestCase):
    def expect(self,values,expected,dtype='Float64'):
        self.assertEqual(tuple(values),tuple(fp.round_bits(F(v),dtype) for v in expected))


class NumericTests(Base):
    def test_ieee_known_words(self):
        self.assertEqual(fp.round_bits(F(1,3),'Float32'),0x3eaaaaab)
        self.assertEqual(fp.round_bits(F(1,3),'Float64'),0x3fd5555555555555)
        self.assertEqual(fp.round_bits(fp.pow2(-149),'Float32'),1)
        self.assertEqual(fp.round_bits(fp.pow2(-1074),'Float64'),1)
        self.assertEqual(fp.round_bits(-fp.pow2(-150),'Float32'),0x80000000)

    def test_ties_even_and_normal_boundary(self):
        self.assertEqual(fp.round_bits(1+fp.pow2(-24),'Float32'),0x3f800000)
        self.assertEqual(fp.round_bits(1+3*fp.pow2(-24),'Float32'),0x3f800002)
        self.assertEqual(fp.round_bits(fp.pow2(-126)-fp.pow2(-150),'Float32'),0x00800000)
        self.assertEqual(fp.round_bits(fp.pow2(-150),'Float32'),0)

    def test_overflow_threshold(self):
        max32=F(2**24-1)*fp.pow2(104)
        self.assertEqual(fp.round_bits(max32,'Float32'),0x7f7fffff)
        self.assertEqual(fp.round_bits(max32+fp.pow2(103),'Float32'),0x7f800000)
        self.assertEqual(fp.round_bits(-max32-fp.pow2(103),'Float32'),0xff800000)

    def test_seeded_ieee_roundtrip(self):
        rng=random.Random(20260926)
        for dtype in ('Float32','Float64'):
            width=fp.info(dtype)[3]
            for _ in range(2048):
                word=rng.getrandbits(width)
                if fp.classify(word,dtype)!='finite': continue
                q=fp.exact(word,dtype)
                self.assertEqual(fp.round_bits(q,dtype,negative_zero=(q==0 and word>>(width-1))),word)
                SEEDED_CASES['ieee_roundtrip']+=1

    def test_independent_mpfr_get_float_rounding(self):
        # MPFR -> native get_flt/get_d provides an independent destination-rounding
        # crosscheck; it does not call our Fraction-to-IEEE codec.
        rng=random.Random(8082609)
        with real.MPFR(256) as m:
            P=C.POINTER(real._MP)
            m.lib.mpfr_get_flt.argtypes=[P,C.c_int]; m.lib.mpfr_get_flt.restype=C.c_float
            m.lib.mpfr_get_d.argtypes=[P,C.c_int]; m.lib.mpfr_get_d.restype=C.c_double
            for dtype in ('Float32','Float64'):
                fn=m.lib.mpfr_get_flt if dtype=='Float32' else m.lib.mpfr_get_d
                for _ in range(128):
                    q=F(rng.randrange(-2**80,2**80),rng.randrange(1,2**50))*fp.pow2(rng.randrange(-200,200))
                    lo,hi=m.evaluate(real.R(q))
                    a=fn(C.byref(lo),m.RN); b=fn(C.byref(hi),m.RN)
                    pack='>f' if dtype=='Float32' else '>d'
                    ab=int.from_bytes(struct.pack(pack,a),'big'); bb=int.from_bytes(struct.pack(pack,b),'big')
                    self.assertEqual(ab,bb)
                    self.assertEqual(fp.round_bits(q,dtype),ab)
                    SEEDED_CASES['mpfr_rounding_crosscheck']+=1

    def test_transcendental_known_words(self):
        self.assertEqual(real.bits(real.pi()),0x400921fb54442d18)
        self.assertEqual(real.bits(real.sqrt(2)),0x3ff6a09e667f3bcd)
        self.assertEqual(real.bits(real.log(2)),0x3fe62e42fefa39ef)
        self.expect(real_values((real.sinpi(F(1,2)),real.cospi(F(1,2)),real.sinpi(1))),(1,0,0))
        self.assertEqual(real.certify(real.exp(F(1,8)))['method'],'directed_mpfr')

    def test_interval_integer_loading_not_nearest(self):
        q=F(2**500+123,2**499+789)
        lo,hi=real.bounds(real.R(q)+real.pi(),128)
        # A higher precision enclosure must intersect the first sound enclosure.
        lo2,hi2=real.bounds(real.R(q)+real.pi(),512)
        self.assertLessEqual(lo,lo2); self.assertGreaterEqual(hi,hi2)




class GeometryTests(Base):
    @covers('GEO-01A','GEO-01B')
    def test_crop_pad(self):
        a=[[[1],[2],[3]],[[4],[5],[6]]]
        self.assertEqual(geo.crop(a,1,0,2,2),[[[2],[3]],[[5],[6]]])
        self.assertEqual(geo.pad([[[7]]],1,1,1,0,[9]),[[[9],[9],[9]],[[9],[7],[9]]])
        with self.assertRaises(ValueError): geo.crop(a,-1,0,1,1)

    @covers('GEO-01C')
    def test_reformat_fit_fill(self):
        q,inside=geo.reformat_point((2,2),(4,2),(4,4),mode='fit')
        self.assertEqual(q,(2,1)); self.assertTrue(inside)
        q,inside=geo.reformat_point((F(1,2),F(1,2)),(4,2),(4,4),mode='fit')
        self.assertFalse(inside)
        q,_=geo.reformat_point((0,0),(4,2),(4,4),mode='fill')
        self.assertEqual(q,(1,0))

    @covers('GEO-02A','GEO-02B','GEO-02C')
    def test_permutations_and_copy_words(self):
        values=[0,2**63-1,-2**63,2**53+1,0x80000000,0x7fa00123]
        a=[[[v] for v in values[:3]],[[v] for v in values[3:]]]
        self.assertEqual(geo.flip(geo.flip(a,x=True,y=True),x=True,y=True),a)
        self.assertEqual(geo.transpose(geo.transpose(a)),a)
        self.assertEqual(geo.rotate_quarter(a,4),a)
        self.assertEqual(geo.rotate_quarter(a,1)[0],[[2**53+1],[0]])
        rng=random.Random(260908)
        for _ in range(64):
            h,w=rng.randrange(1,8),rng.randrange(1,8)
            a=[[[rng.getrandbits(64)] for _ in range(w)] for _ in range(h)]
            self.assertEqual(geo.rotate_quarter(geo.rotate_quarter(a,1),3),a)
            SEEDED_CASES['permutation_roundtrip']+=1

    @covers('GEO-04A')
    def test_affine_inverse_and_singular_direction(self):
        self.expect(geo.affine_bits((F(3,2),F(1,2)),[[1,0,2],[0,1,-1]]),(F(7,2),F(-1,2)))
        self.expect(geo.affine_bits((3,5),[[2,0,1],[0,2,1]],'forward'),(1,2))
        self.expect(geo.affine_bits((3,5),[[0,0,1],[0,0,2]]),(1,2))
        with self.assertRaises(ValueError): geo.affine_bits((3,5),[[0,0,1],[0,0,2]],'forward')
        self.assertEqual(geo.center(0,0,(2**60,0))[0],F(2**61+1,2))

    @covers('GEO-04B')
    def test_affine_landmark_and_shear_order(self):
        m=geo.build_affine_matrix(angle_deg=90,pivot=(1,1))
        self.expect(m[0],(0,-1,2)); self.expect(m[1],(1,0,0))
        m=geo.build_affine_matrix(shear=(2,3))
        self.expect(m[0],(1,2,0)); self.expect(m[1],(3,7,0))

    @covers('GEO-04C')
    def test_affine_workflow(self):
        q=tuple(fp.exact(b) for b in geo.affine_bits((F(1,2),F(1,2)),[[1,0,1],[0,1,0]]))
        out,_=sampling.sample(scalar_image([[10,20]]),*q,kernel='nearest')
        self.expect(out,(20,))

    @covers('GEO-05A')
    def test_homography_pole_and_sign(self):
        H=[[1,0,0],[0,1,0],[1,0,-1]]
        out,valid=geo.homography_bits((1,2),H); self.assertFalse(valid); self.assertEqual(out,(0,0))
        out,valid=geo.homography_bits((0,2),H); self.assertTrue(valid); self.expect(out,(0,-2))

    @covers('GEO-05B','GEO-05C')
    def test_corner_pin_with_zero_h22(self):
        source=[(0,1),(1,1),(1,2),(0,2)]
        target=[(0,2),(1,2),(F(1,2),F(3,2)),(0,F(3,2))]
        H=geo.solve_corner_pin(source,target)
        self.assertEqual(H[2][2],0)
        for p,q in zip(source,target):
            out,ok=geo.homography_bits(p,H); self.assertTrue(ok); self.expect(out,q)
        with self.assertRaises(ValueError): geo.solve_corner_pin([(0,0)]*4,[(1,1)]*4)

    @covers('GEO-06D')
    def test_normalized_st(self):
        out,ok=geo.decode_st((F(1,8),F(3,4)),4,2,v_axis='up')
        self.assertEqual(out,(F(1,2),F(1,2))); self.assertTrue(ok)
        out,_=geo.decode_st((0,1),4,2,convention='center',v_axis='up')
        self.assertEqual(out,(F(1,2),F(1,2)))
        out,ok=geo.decode_st(Poison(),4,2,encoded_valid=0)
        self.assertFalse(ok); self.assertEqual(out,(0,0))

    @covers('GEO-07A','GEO-07B','GEO-07C')
    def test_displacement_units_and_map_roundtrip(self):
        d=geo.decode_displacement((F(3,4),F(1,4)),offset=(F(1,2),F(1,2)),scale=(8,8))
        self.assertEqual(d,(2,-2))
        d=geo.decode_displacement((F(3,4),F(1,4)),offset=(F(1,2),F(1,2)),scale=(8,8),units='fraction_of_extent',canvas_size=(4,2))
        self.assertEqual(d,(8,-4))
        p=(F(1,2),F(3,2)); m=geo.displacement_to_map(p,d)
        self.assertEqual(geo.map_to_displacement(p,m),d)

    @covers('GEO-08A')
    def test_compose_not_displacement_addition(self):
        outer=[[(1,1),(3,1)],[(1,3),(3,3)]] # 2*p on center lattice
        out,valid=geo.compose_maps(outer,(1,1),1)
        self.assertTrue(valid); self.expect(out,(2,2))
        out,valid=geo.compose_maps(Poison(),Poison(),0)
        self.assertFalse(valid); self.assertEqual(out,(0,0))
        _,valid=geo.compose_maps(outer,(0,0),1)
        self.assertFalse(valid)


class SamplingTests(Base):
    @covers('GEO-03A','GEO-06A')
    def test_nearest_tie_and_integer_labels(self):
        out=sampling.resize([[[10],[20]]],3,1,kernel='nearest',dtype='Int64')
        self.assertEqual(out,[[[10],[20],[20]]])
        self.assertEqual(sampling.axis_taps(F(-3,2),'nearest')[0][0],-1)
        word=2**63-1
        self.assertEqual(sampling.resize([[[word]]],2,2,kernel='nearest',dtype='Int64'),[[[word],[word]],[[word],[word]]])
        with self.assertRaises(ValueError): sampling.resize([[[10]]],2,2,kernel='nearest',antialias=True)

    @covers('GEO-03B')
    def test_resize_linear_reference(self):
        out=sampling.resize(scalar_image([[0,1]]),3,1,kernel='linear',antialias=False)
        self.expect([p[0] for p in out[0]],(0,F(1,2),1))
        out=sampling.resize(scalar_image([[0,1,0,1]]),1,1,kernel='linear',antialias=True)
        self.expect(out[0][0],(F(1,2),))

    @covers('GEO-03C')
    def test_area_exact_odd_sizes(self):
        out=sampling.resize(scalar_image([[0,0,9]]),2,1,kernel='area')
        self.expect([p[0] for p in out[0]],(0,6))
        out=sampling.resize(scalar_image([[0,2],[4,6]]),1,1,kernel='area')
        self.expect(out[0][0],(3,))
        self.assertEqual([i for i,_ in sampling.area_axis(1,2)],[1])

    @covers('GEO-06B')
    def test_filter_polynomials_and_lanczos_zeros(self):
        self.assertEqual(real.rational(sampling.kernel_value(F(1,2),'keys_a')),F(9,16))
        self.assertEqual(real.rational(sampling.kernel_value(F(3,2),'keys_a')),F(-1,16))
        self.assertEqual(real.rational(sampling.kernel_value(0,'mitchell_bc')),F(8,9))
        for k in ('linear','keys_a','mitchell_bc','lanczos2','lanczos3'):
            taps=sampling.axis_taps(F(1,4),k)
            self.assertEqual(real.bits(sum((w for _,w in taps),real.R(0))),fp.round_bits(1))
        self.assertEqual(real.bits(sampling.kernel_value(1,'lanczos3')),0)
        self.assertEqual(len(sampling.axis_taps(0,'lanczos3')),1)

    @covers('GEO-06A','GEO-06B')
    def test_boundary_modes(self):
        self.assertEqual([sampling.boundary_index(i,3,'reflect_edge') for i in range(-4,7)],[2,2,1,0,0,1,2,2,1,0,0])
        self.assertEqual([sampling.boundary_index(i,3,'reflect101') for i in range(-2,6)],[2,1,0,1,2,1,0,1])
        self.assertEqual(sampling.boundary_index(-10**50,3,'wrap'),(-10**50)%3)
        self.assertEqual(sampling.boundary_index(-100,1,'reflect101'),0)
        out,inside=sampling.sample(scalar_image([[8]]),0,F(1,2),border='constant',border_value=[0])
        self.expect(out,(4,)); self.assertFalse(inside)

    @covers('GEO-06B')
    def test_raw_copy_and_ieee_categories(self):
        snan=0x7ff0000000000123; inf=0x7ff0000000000000; neginf=0xfff0000000000000
        self.assertEqual(sampling.weighted_raw([(0,0,1,snan)]),snan)
        self.assertEqual(fp.classify(sampling.weighted_raw([(0,0,F(1,2),inf),(0,1,F(1,2),snan)])),'nan')
        self.assertEqual(fp.classify(sampling.weighted_raw([(0,0,F(1,2),inf),(0,1,F(1,2),neginf)])),'nan')
        self.assertEqual(sampling.weighted_raw([(0,0,1,0x8000000000000000)]),0x8000000000000000)
        self.assertEqual(sampling.weighted_raw([(0,0,F(1,2),fp.round_bits(-1)),(0,1,F(1,2),fp.round_bits(1))]),0)




    @covers('GEO-06A','GEO-06B')
    def test_invalid_map_short_circuit(self):
        out,valid,inside=sampling.remap_point(Poison(),Poison(),0,invalid_value=[123])
        self.assertEqual((out,valid,inside),([123],0,False))

    @covers('GEO-15A')
    def test_odd_mip_pyramid(self):
        source=scalar_image([[0,0,9]])
        levels=sampling.build_box_mip_pyramid(source)
        self.assertIs(levels[0],source)
        self.assertEqual([len(x[0]) for x in levels],[3,2,1])
        self.expect([p[0] for p in levels[1][0]],(0,6))
        self.expect(levels[2][0][0],(3,))

    @covers('GEO-15B')
    def test_mip_lod_stage_and_unused_level(self):
        source=scalar_image([[0,0,9]])
        levels=sampling.build_box_mip_pyramid(source)
        self.expect(sampling.sample_mip_trilinear(levels,F(3,2),F(1,2),2),(3,))
        self.expect(sampling.sample_mip_trilinear([scalar_image([[7]]),Poison()],F(1,2),F(1,2),0),(7,))
        self.expect(sampling.sample_mip_trilinear(levels,F(3,2),F(1,2),F(1,2)),(F(3,2),))


class InverseTests(Base):
    @covers('GEO-09A','GEO-09B')
    def test_identity_shared_edge_and_outside(self):
        field=[[(F(1,2)+x,F(1,2)+y) for x in range(3)] for y in range(3)]
        for model in ('triangulated','bilinear'):
            r=inv.invert_point(field,(F(3,2),F(3,2)),model=model)
            self.assertEqual((r['valid'],r['distinct_roots']),(1,1)); self.expect(r['map_bits'],(F(3,2),F(3,2)))
            self.assertEqual(inv.invert_point(field,(-1,-1),model=model)['reason'],1)

    @covers('GEO-09A','GEO-09B')
    def test_mirror_orientation(self):
        field=[[(1,0),(0,0)],[(1,1),(0,1)]]
        for model in ('triangulated','bilinear'):
            self.assertEqual(inv.invert_point(field,(F(1,2),F(1,2)),model=model)['reason'],3)
            self.assertEqual(inv.invert_point(field,(F(1,2),F(1,2)),model=model,orientation='any_nonzero')['reason'],0)

    @covers('GEO-09B')
    def test_bilinear_fold_all_roots(self):
        field=[[(0,0),(1,0)],[(1,0),(2,1)]]
        r=inv.invert_point(field,(1,F(3,16)))
        self.assertEqual((r['reason'],r['distinct_roots']),(2,2))
        self.assertEqual(set(map(tuple,r['exact_roots'])),{('3/4','5/4'),('5/4','3/4')})

    @covers('GEO-09A','GEO-09B')
    def test_continuum_and_unique_singular_corner(self):
        field=[[(0,0),(1,0)],[(1,0),(2,0)]]
        for model in ('triangulated','bilinear'):
            r=inv.invert_point(field,(1,0),model=model); self.assertEqual(r['reason'],2)
            r=inv.invert_point(field,(0,0),model=model); self.assertEqual(r['reason'],3)
            self.assertEqual(r['distinct_roots'],1)
        constant=[[(0,0)]*2 for _ in range(2)]
        self.assertTrue(inv.invert_point(constant,(0,0))['continuum'])

    @covers('GEO-09A','GEO-09B')
    def test_invalid_control_is_domain_hole(self):
        field=[[(0,0),(1,0)],[(0,1),Poison()]]
        valid=[[1,1],[1,0]]
        self.assertEqual(inv.invert_point(field,(F(1,2),F(1,2)),valid=valid)['reason'],1)
        with self.assertRaises(ValueError): inv.invert_point([[(0,0)]*2]*2,(0,0),valid=[[1,2],[1,1]])


class DeformationTests(Base):
    @covers('GEO-10A')
    def test_bilinear_grid(self):
        nodes=[[(2,3),(4,3)],[(2,5),(4,5)]]
        out,ok=deform.bilinear_grid(nodes,(F(1,2),F(1,2)))
        self.assertTrue(ok); self.expect(real_values(out),(3,4))
        self.assertFalse(deform.bilinear_grid(nodes,(-1,0))[1])
        self.assertFalse(deform.bilinear_grid(nodes,(F(1,2),F(1,2)),valid=[[1,1],[1,0]])[1])

    @covers('GEO-10B')
    def test_ffd_partition_and_noninterpolation(self):
        for t in (0,F(1,4),F(1,2),1): self.assertEqual(sum(deform.cubic_basis(t)),1)
        out,ok=deform.bspline_ffd([[(2,-1)]*4 for _ in range(4)],(F(3,2),F(3,2)))
        self.assertTrue(ok); self.expect(real_values(out),(F(7,2),F(1,2)))
        nodes=[[(0,0)]*4 for _ in range(4)]; nodes[1][1]=(1,0)
        out,ok=deform.bspline_ffd(nodes,(1,1))
        self.expect(real_values(out),(F(13,9),1)); self.assertTrue(ok)

    @covers('GEO-10C')
    def test_tps_affine_and_smoothing(self):
        p=[(0,0),(1,0),(0,1),(1,1)]; q=[(x+2,y-1) for x,y in p]
        for lam in (0,1): self.expect(real_values(deform.tps(p,q,(F(1,4),F(1,2)),regularization=lam)),(F(9,4),F(-1,2)))
        q=[(0,0),(1,0),(0,1),(2,1)]
        out=deform.tps(p,q,(1,1),regularization=1)
        expected=2-1/(4*(1+real.log(2))) # Symmetry-derived four-corner smoothing witness.
        self.assertEqual(real.bits(out[0]),real.bits(expected)); self.assertNotEqual(real.bits(out[0]),fp.round_bits(2))
        self.expect(real_values(deform.tps(p,q,(1,1),regularization=0)),(2,1))

    @covers('GEO-10D','GEO-10E','GEO-10F')
    def test_mls_models_and_handle_branch(self):
        p=[(0,0),(1,0),(0,1),(1,1)]; q=[(-y+2,x-1) for x,y in p]
        for model in ('affine','similarity','rigid'):
            out,ok=deform.mls(p,q,(F(1,4),F(1,2)),model=model)
            self.assertTrue(ok); self.expect(real_values(out),(F(3,2),F(-3,4)))
            out,ok=deform.mls(p,q,(1,0),model=model); self.expect(real_values(out),(2,0))
        collapsed=[(2,3)]*4
        self.assertFalse(deform.mls(p,collapsed,(F(1,2),F(1,2)),model='rigid')[1])
        self.expect(real_values(deform.mls(p,collapsed,(F(1,2),F(1,2)),model='similarity')[0]),(2,3))

    @covers('GEO-11A')
    def test_push_and_frozen_short_circuit(self):
        self.assertEqual(deform.brush_gain(Poison(),strength=0,freeze=Poison()),0)
        self.assertEqual(deform.brush_gain(Poison(),strength=1,freeze=1),0)
        g=deform.brush_gain((0,0),strength=1,freeze=0,center_value=(0,0),radius=2)
        self.assertEqual(deform.brush_pullback((0,0),g,kind='push',delta=(1,-2)),(-1,2))

    @covers('GEO-11B')
    def test_twirl_landmark(self):
        g=deform.brush_gain((1,0),strength=1,freeze=0,center_value=(0,0),radius=2)
        self.assertEqual(g,F(9,16))
        self.assertEqual(deform.brush_pullback((1,0),g,kind='twirl',angle_degree=160),(0,-1))

    @covers('GEO-11C','GEO-11D')
    def test_pucker_and_bloat_direction(self):
        self.assertEqual(deform.brush_pullback((1,0),F(9,16),kind='pucker'),(F(25,16),0))
        self.assertEqual(deform.brush_pullback((1,0),F(9,16),kind='bloat'),(F(23,32),0))

    @covers('GEO-11E')
    def test_reconstruct_endpoints(self):
        old=[fp.round_bits(10),fp.round_bits(20)]; ref=[fp.round_bits(2),fp.round_bits(4)]
        self.expect(deform.reconstruct_values(old,ref,F(1,4)),(8,16))
        self.assertEqual(deform.reconstruct_values(old,Poison(),0),tuple(old))
        self.assertEqual(deform.reconstruct_values(Poison(),ref,1),tuple(ref))

    @covers('GEO-11F')
    def test_ordered_stamps_are_not_commutative(self):
        field=image([[[x+F(1,2),y+F(1,2)] for x in range(3)] for y in range(3)])
        valid=[[1]*3 for _ in range(3)]
        a={'kind':'push','center':(F(3,2),F(3,2)),'radius':4,'strength':F(1,2),'delta':(F(1,4),0)}
        b={'kind':'twirl','center':(F(3,2),F(3,2)),'radius':4,'strength':F(1,2),'angle_degree':30}
        ab,_=deform.ordered_stamps(field,valid,[a,b]); ba,_=deform.ordered_stamps(field,valid,[b,a])
        self.assertNotEqual(ab[1][1],ba[1][1])
        out,ov=deform.ordered_stamps(field,valid,[{'kind':'push','strength':0}])
        self.assertEqual(out,field); self.assertEqual(ov,valid)


class ProjectionTests(Base):
    @covers(*[f'PRJ-{i:02d}A' for i in range(1,6)])
    def test_ideal_forward_45_degree(self):
        expected={'perspective':real.R(1),'stereographic':2*(real.sqrt(2)-1),
                  'equidistant':real.pi()/4,'equisolid':real.sqrt(2-real.sqrt(2)),
                  'orthographic':1/real.sqrt(2)}
        for model in prj.MODELS:
            out,valid=prj.project_ideal((1,0,1),(1,1,0,0,0),model=model,theta_max_degree=75)
            self.assertTrue(valid); self.assertEqual(prj.publish(out),(real.bits(expected[model]),0))

    @covers(*[f'PRJ-{i:02d}B' for i in range(1,6)])
    def test_ideal_inverse_analytic_directions(self):
        expected={'perspective':(1/real.sqrt(2),0,1/real.sqrt(2)),
                  'stereographic':(F(4,5),0,F(3,5)),
                  'equidistant':(real.sin(1),0,real.cos(1)),
                  'equisolid':(real.sqrt(3)/2,0,F(1,2)),
                  'orthographic':(1,0,0)}
        for model in prj.MODELS:
            out,valid=prj.unproject_ideal((1,0),(1,1,0,0,0),model=model,theta_max_degree=90 if model=='orthographic' else 75)
            self.assertTrue(valid); self.assertEqual(prj.publish(out),real_values(expected[model]))
        out,valid=prj.unproject_ideal((1,1),(1,1,0,0,0),model='stereographic',theta_max_degree=120)
        self.expect(prj.publish(out),(F(2,3),F(2,3),F(1,3)))

    @covers(*[f'PRJ-{i:02d}{s}' for i in range(1,6) for s in ('A','B')])
    def test_ideal_axes_domains_and_skew(self):
        K=(2,3,10,20,F(1,4))
        for model in prj.MODELS:
            self.expect(prj.publish(prj.project_ideal((0,0,1),K,model=model,theta_max_degree=75)[0]),(10,20))
            self.expect(prj.publish(prj.unproject_ideal((10,20),K,model=model,theta_max_degree=75)[0]),(0,0,1))
            self.assertFalse(prj.project_ideal((0,0,-1),K,model=model,theta_max_degree=75)[1])
        self.expect(prj.publish(prj.project_ideal((1,1,2),K,model='perspective',theta_max_degree=75)[0]),(F(45,4),F(43,2)))
        with self.assertRaises(ValueError): prj.project_ideal((0,0,0),K,model='perspective',theta_max_degree=75)
        self.assertFalse(prj.unproject_ideal((2,0),(1,1,0,0,0),model='orthographic',theta_max_degree=90)[1])

    @covers('PRJ-07A','PRJ-07B')
    def test_equirect_seam_poles_wrap(self):
        self.expect(prj.publish(prj.project_equirectangular((0,0,-1),(8,4))[0]),(0,2))
        self.expect(prj.publish(prj.project_equirectangular((0,-1,0),(8,4))[0]),(4,0))
        self.expect(prj.publish(prj.unproject_equirectangular((4,2),(8,4))[0]),(0,0,1))
        self.assertEqual(prj.publish(prj.unproject_equirectangular((12,2),(8,4))[0]),prj.publish(prj.unproject_equirectangular((4,2),(8,4))[0]))
        self.assertFalse(prj.unproject_equirectangular((4,-1),(8,4))[1])

    @covers('PRJ-07C','PRJ-07D')
    def test_cube_axes_and_exact_ties(self):
        for face,(normal,_,_) in enumerate(prj.FACE_AXES):
            out,f,valid=prj.project_cubemap(normal,(4,4))
            self.assertEqual((f,valid),(face,True)); self.expect(prj.publish(out),(2,2))
            out,valid=prj.unproject_cubemap((2,2),face,(4,4)); self.expect(prj.publish(out),normal)
        out,face,_=prj.project_cubemap((1,1,1),(4,4)); self.assertEqual(face,0); self.expect(prj.publish(out),(0,4))
        self.assertFalse(prj.unproject_cubemap((5,2),0,(4,4))[1])

    @covers('PRJ-07E','PRJ-07F')
    def test_dual_stereo_hemisphere_and_disk(self):
        out,face,valid=prj.project_dual_stereographic((0,0,-1),(4,4))
        self.assertEqual((face,valid),(1,True)); self.expect(prj.publish(out),(2,2))
        self.assertEqual(prj.project_dual_stereographic((1,0,0),(4,4))[1],0)
        out,valid=prj.unproject_dual_stereographic((2,2),1,(4,4)); self.expect(prj.publish(out),(0,0,-1))
        self.assertFalse(prj.unproject_dual_stereographic((0,0),0,(4,4))[1])

    @covers('GEO-14A')
    def test_reprojection_reference_stages(self):
        target={'name':'equirectangular','size':(8,4)}; source={'name':'cubemap','size':(2,2)}
        out,face,valid=prj.reproject((4,2),target,source,(1,0,1,0))
        self.assertTrue(valid); self.assertEqual(face,0); self.expect(out,(1,1))
        model={'name':'stereographic','K':(1,1,0,0,0),'theta_max_degree':120}
        uv=(F(1,2),F(1,4))
        q,_=prj.unproject_ideal(uv,model['K'],model='stereographic',theta_max_degree=120)
        stored_q=tuple(fp.exact(v) for v in prj.publish(q))
        expected,_=prj.project_ideal(stored_q,model['K'],model='stereographic',theta_max_degree=120)
        self.assertEqual(prj.reproject(uv,model,model,(1,0,0,0))[0],prj.publish(expected))

    @covers('GEO-14B')
    def test_chart_tap_transport(self):
        faces=[scalar_image([[i+1,i+1],[i+1,i+1]]) for i in range(6)]
        self.expect(prj.sample_chart(faces,(2,1),4,chart='cubemap')['values'],(3,))
        pano=[scalar_image([[1,3]])]
        self.expect(prj.sample_chart(pano,(0,F(1,2)),0,chart='equirectangular')['values'],(2,))
        with self.assertRaises(ValueError): prj.sample_chart(faces[:2],(1,1),0,chart='dual_stereographic',kernel='linear')

    @covers('GEO-12A','GEO-12C')
    def test_polar_and_logpolar_forward(self):
        out,valid=prj.make_polar_point((F(1,2),0),(0,0),(0,2)); self.expect(prj.publish(out),(1,0))
        out,valid=prj.make_polar_point((F(1,2),F(1,4)),(0,0),(0,2)); self.expect(prj.publish(out),(0,1))
        out,valid=prj.make_polar_point((F(1,2),0),(0,0),(1,4),logarithmic=True); self.expect(prj.publish(out),(2,0))

    @covers('GEO-12B','GEO-12D')
    def test_unpolar_seam_and_log_center(self):
        out,valid=prj.make_unpolar_point((0,0),(0,0),(0,2),(10,20)); self.assertTrue(valid); self.expect(prj.publish(out),(0,0))
        out,valid=prj.make_unpolar_point((2,0),(0,0),(1,4),(10,20),logarithmic=True); self.assertTrue(valid); self.expect(prj.publish(out),(5,0))
        self.assertFalse(prj.make_unpolar_point((0,0),(0,0),(1,4),(10,20),logarithmic=True)[1])
        out,valid=prj.make_unpolar_point((0,1),(0,0),(0,2),(10,20)); self.expect(prj.publish(out),(5,5))


class LensTests(Base):
    @covers('GEO-13A')
    def test_brown_forward_coefficients(self):
        out,ok=lens.brown_forward((1,0),(1,0,0,0,0)); self.expect(real_values(out),(2,0)); self.assertTrue(ok)
        out,ok=lens.brown_forward((1,1),(0,0,1,0,0)); self.expect(real_values(out),(3,5))
        self.assertFalse(lens.brown_forward((1,0),(0,0,0,0,0,-1,0,0),model='opencv_rational8')[1])
        out,ok=lens.brown_forward((1,0),(0,0,0,0,0,-2,0,0),model='opencv_rational8'); self.expect(real_values(out),(-1,0)); self.assertTrue(ok)

    @covers('GEO-13B')
    def test_brown_radial_global_unique_and_fold(self):
        out=lens.brown_inverse_radial((2,0),(1,0,0,0,0)); self.assertEqual(out['reason'],0); self.expect(out['map_bits'],(1,0))
        out=lens.brown_inverse_radial((F(1,8),0),(-1,0,0,0,0)); self.assertEqual((out['reason'],out['distinct_roots']),(2,3))
        out=lens.brown_inverse_radial((0,0),(-F(1,2),0,0,0,0),domain=(1,2,1,2)); self.assertEqual((out['reason'],out['distinct_roots']),(3,1))

    @covers('GEO-13B')
    def test_brown_pole_and_explicit_unsupported_tangential_inverse(self):
        with self.assertRaises(ValueError): lens.brown_inverse_radial((0,0),(0,0,0,0,0,-1,0,0),model='opencv_rational8')
        with self.assertRaises(real.OracleUnresolved): lens.brown_inverse_radial((0,0),(0,0,F(1,8),0,0))

    @covers('GEO-13C')
    def test_lens_workflow_identity(self):
        K=(2,2,F(1,2),F(1,2),0); uv=(F(3,2),F(1,2))
        p=prj.undo_k(uv,K)
        out,ok=lens.brown_forward(p,(0,0,0,0,0)); self.assertTrue(ok)
        self.expect(prj.publish(prj.apply_k(out,K)),uv)

    @covers('PRJ-06A','PRJ-06B')
    def test_theta4_zero_is_equidistant(self):
        K=(1,1,0,0,0)
        out,ok=lens.project_theta4((1,0,1),K,(0,0,0,0),theta_max_degree=75)
        self.assertEqual(prj.publish(out),(real.bits(real.pi()/4),0)); self.assertNotEqual(prj.publish(out)[0],fp.round_bits(1))
        out,ok=lens.unproject_theta4((F(1,2),0),K,(0,0,0,0),theta_max_degree=75)
        self.assertEqual(prj.publish(out),real_values((real.sin(F(1,2)),0,real.cos(F(1,2)))))

    @covers('PRJ-06A','PRJ-06B')
    def test_theta4_nonzero_root_and_global_monotonicity(self):
        # theta=1/2 and k1=1/8 -> distorted radius=33/64, all valid binary inputs.
        out,ok=lens.unproject_theta4((F(33,64),0),(1,1,0,0,0),(F(1,8),0,0,0),theta_max_degree=75)
        self.assertTrue(ok); self.assertEqual(prj.publish(out),real_values((real.sin(F(1,2)),0,real.cos(F(1,2)))))
        with self.assertRaises(ValueError): lens.validate_theta4((-1,0,0,0),75)
        with self.assertRaises(ValueError): lens.validate_theta4((0,0,0,0),90)


class FootprintTests(Base):
    @covers('GEO-15D')
    def test_map_jacobian_support(self):
        field=[[(2*x+3*y,-x+4*y) for x in range(3)] for y in range(3)]
        valid=[[1]*3 for _ in range(3)]; valid[1][1]=0
        out=footprint.estimate_map_jacobian(field,1,1,valid)
        self.assertEqual(out['valid'],1); self.assertNotIn((1,1),out['support'])
        self.expect(out['jacobian_bits'][0],(2,3)); self.expect(out['jacobian_bits'][1],(-1,4))
        out=footprint.estimate_map_jacobian([[Poison()]],0,0,[[0]])
        self.assertEqual(out['valid'],1); self.assertEqual(out['support'],[])

    @covers('GEO-15C')
    def test_ewa_svd_and_rotation_invariance(self):
        C,a2,b2=footprint.ellipse_covariance(((4,0),(0,1)),2)
        self.expect(real_values((C[0][0],C[0][1],C[1][1])),(16,0,4))
        C2,_,_=footprint.ellipse_covariance(((0,4),(-1,0)),2) # Same JJ^T.
        self.assertEqual(real_values(C[0]+C[1]),real_values(C2[0]+C2[1]))

    @covers('GEO-15C')
    def test_ewa_unit_copy_and_open_support(self):
        word=0x8000000000000000
        out=footprint.sample_ewa([[[word]]],(F(1,2),F(1,2)),((0,0),(0,0)))
        self.assertEqual(out['values'],[word]); self.assertEqual(out['support'],[(0,0)])
        taps,_=footprint.ewa_taps((F(1,2),F(1,2)),((1,0),(0,1)))
        self.assertEqual([(y,x) for y,x,_ in taps],[(0,0)])

    @covers('GEO-15C')
    def test_ewa_gaussian_constant_and_budget(self):
        a=image([[[3,1] for _ in range(3)] for _ in range(3)])
        out=footprint.sample_ewa(a,(F(3,2),F(3,2)),((2,0),(0,1)))
        self.expect([out['values'][0],out['values'][1]],(3,1))
        with self.assertRaises(real.OracleUnresolved): footprint.ewa_taps((0,0),((100,0),(0,100)),max_candidates=10)
        out=footprint.sample_ewa(Poison(),Poison(),Poison(),map_valid=0,invalid_value=[1])
        self.assertEqual(out['values'],[1])


class RasterTests(Base):
    @covers('PRJ-08A')
    def test_ray_triangle_barycentric(self):
        V=[(-1,-1,2),(1,-1,2),(0,1,2)]; A=[[fp.round_bits(v)] for v in (10,20,30)]
        out=raster.raster_sample(V,[(0,1,2)],(0,0,1),A)
        self.assertEqual((out['hit'],out['triangle_id']),(1,0)); self.expect(out['samples'],(F(45,2),))
        self.expect(out['barycentric'],(F(1,4),F(1,4),F(1,2))); self.expect([out['depth']],(2,))

    @covers('PRJ-08A')
    def test_shared_edge_tie_and_no_attribute_read(self):
        V=[(-1,-1,2),(1,-1,2),(1,1,2),(-1,1,2)]; T=[(0,1,2),(0,2,3)]
        out=raster.raster_sample(V,T,(0,0,1),Poison(),need_attributes=False)
        self.assertEqual(out['triangle_id'],0); self.assertEqual(out['attribute_reads'],[])
        A=[[fp.round_bits(2)],Poison(),[fp.round_bits(4)],Poison()]
        out=raster.raster_sample(V,T,(0,0,1),A)
        self.expect(out['samples'],(3,)); self.assertEqual(out['attribute_reads'],[(0,0),(2,0)])

    @covers('PRJ-08A')
    def test_culling_radial_clip_and_empty_mesh(self):
        V=[(-1,-1,2),(1,-1,2),(0,1,2)]
        self.assertEqual(raster.raster_sample(V,[(0,1,2)],(0,0,1),need_attributes=False,cull='back')['hit'],0)
        self.assertEqual(raster.raster_sample(V,[(0,1,2)],(0,0,2),need_attributes=False,near_far=(1,3))['depth'],fp.round_bits(2))
        self.assertEqual(raster.raster_sample(V,[(0,1,2)],(0,0,1),need_attributes=False,near_far=(3,4))['hit'],0)
        out=raster.raster_sample([Poison()]*3,[Poison()],(0,0,1),triangle_count=0,need_attributes=False)
        self.assertEqual((out['hit'],out['triangle_id'],out['geometry_vertex_reads']),(0,-1,[]))

    @covers('PRJ-08A')
    def test_small_canvas_real_camera_stage(self):
        V=[(-2,-2,2),(2,-2,2),(0,2,2)]; A=[[fp.round_bits(7)] for _ in range(3)]
        camera={'name':'perspective','K':(1,1,F(1,2),F(1,2),0),'theta_max_degree':75}
        out=raster.rasterize_canvas(V,[(0,1,2)],A,camera,(1,1))
        self.assertEqual(out[0][0][0]['hit'],1); self.expect(out[0][0][0]['samples'],(7,))

    @covers('PRJ-08B')
    def test_resolve_coverage_not_alpha(self):
        red=[fp.round_bits(v) for v in (1,0,0,1)]; background=[0,0,0,0]
        out=raster.resolve_raw_samples([red,red,Poison(),Poison()],[1,1,0,0],background)
        self.expect(out['values'],(F(1,2),0,0,F(1,2))); self.assertEqual(out['coverage'],fp.round_bits(F(1,2)))
        out=raster.resolve_raw_samples([red]*4,[1]*4,Poison())
        self.assertFalse(out['background_read'])

    @covers('PRJ-08C')
    def test_radial_log_depth_landmarks_and_miss(self):
        for depth,expected in ((1,-1),(2,0),(4,1)):
            out,valid=raster.encode_radial_log_depth(depth,1,(1,4)); self.assertTrue(valid); self.expect([out],(expected,))
        self.assertEqual(raster.encode_radial_log_depth(Poison(),0,(1,4)),(0,False))
        with self.assertRaises(ValueError): raster.encode_radial_log_depth(5,1,(1,4))

    @covers('PRJ-08A')
    def test_stereographic_arc_exceeds_vertex_bbox(self):
        top=(real.sqrt(5)-1)/2
        self.assertGreater(real.compare(top,F(1,2)),0)
        # Circle u^2+(v+1/2)^2=5/4, from the exact great-circle plane.
        self.assertEqual(real.bits(top),0x3fe3c6ef372fe950)


class BoundaryReferenceTests(Base):
    @covers('GEO-01C')
    def test_reformat_aspect_alignment_and_origins(self):
        q,v=geo.reformat_point((F(11,2),F(15,2)),(4,2),(4,4),
            src_origin=(10,20),dst_origin=(5,7),src_aspect=2,align=(0,0))
        self.assertTrue(v); self.assertEqual(q,(F(21,2),F(21)))
        q,v=geo.reformat_point((F(11,2),F(17,2)),(4,2),(4,4),
            src_origin=(10,20),dst_origin=(5,7),src_aspect=2,align=(0,0))
        self.assertFalse(v)
        q,v=geo.reformat_point((F(1,2),F(1,2)),(4,2),(4,4),
                              src_aspect=2,dst_aspect=1,mode='stretch')
        self.assertTrue(v); self.assertEqual(q,(F(1,2),F(1,4)))
        with self.assertRaises(ValueError): geo.reformat_point((0,0),(4,2),(4,4),align=(2,0))

    @covers('GEO-01B','GEO-06B')
    def test_independent_axis_boundaries(self):
        src=scalar_image([[1,2],[3,4]])
        p,inside=sampling.sample(src,F(-1,2),F(-1,2),kernel='nearest',
                                boundary_x='wrap',boundary_y='clamp')
        self.expect(p,(2,)); self.assertFalse(inside)
        padded=geo.pad(src,1,1,1,1,[fp.round_bits(9)],
                       boundary_x='reflect_101',boundary_y='constant')
        self.expect(padded[0][0],(9,));self.expect(padded[1][0],(2,))
        self.assertEqual(sampling.boundary_index(-1,2,'reflect_101'),1)






class RawAndChartReferences(Base):
    @covers('GEO-06B')
    def test_channels_have_no_alpha_role(self):
        source=image([[[1,0,0,1],[0,0,1,0]]])
        result,_=sampling.sample(source,1,F(1,2))
        self.expect(result,(F(1,2),0,F(1,2),F(1,2)))
        source=image([[[2,-4,0],[6,8,9]]])
        result,_=sampling.sample(source,1,F(1,2))
        self.expect(result,(4,2,F(9,2)))

    @covers('PRJ-08B')
    def test_resolve_background_and_coverage_are_independent(self):
        value=[fp.round_bits(v) for v in (2,-4,7)]
        background=[fp.round_bits(v) for v in (10,2,3)]
        result=raster.resolve_raw_samples([value,Poison(),Poison(),Poison()],[1,0,0,0],background)
        self.expect(result['values'],(8,F(1,2),4))
        self.expect([result['coverage']],(F(1,4),))
        result=raster.resolve_raw_samples(Poison(),[0]*4,background)
        self.assertEqual(result['values'],background)
        self.assertEqual(result['coverage'],0)
        result=raster.resolve_raw_samples([value]*4,[1]*4,Poison())
        self.assertEqual(result['values'],value)
        self.assertFalse(result['background_read'])

    @covers('PRJ-08A')
    def test_nearest_surface_does_not_interpret_fourth_channel(self):
        far=[(-1,-1,4),(1,-1,4),(0,1,4)]
        near=[(-1,-1,2),(1,-1,2),(0,1,2)]
        attrs=[[fp.round_bits(v) for v in (9,0,0,1)]]*3
        attrs += [[fp.round_bits(v) for v in (2,3,4,0)]]*3
        result=raster.raster_sample(far+near,[(0,1,2),(3,4,5)],(0,0,1),attrs,channels=4)
        self.assertEqual(result['triangle_id'],1)
        self.expect(result['samples'],(2,3,4,0))

    @covers('GEO-14B','PRJ-07E','PRJ-07F')
    def test_dual_disk_tap_and_rectangular_canvas(self):
        faces=[scalar_image([[7]*4 for _ in range(4)]) for _ in range(2)]
        result=prj.sample_chart(faces,(F(3,5),F(3,5)),0,chart='dual_stereographic',
                                kernel='nearest',invalid_value=[fp.round_bits(9)])
        self.assertEqual((result['valid'],result['in_bounds']),(0,False))
        self.expect(result['values'],(9,))
        rectangle=[scalar_image([[5]*4 for _ in range(2)]) for _ in range(2)]
        result=prj.sample_chart(rectangle,(F(3,2),F(1,2)),0,chart='dual_stereographic',kernel='nearest')
        self.assertEqual(result['valid'],1); self.expect(result['values'],(5,))
        uv,face,valid=prj.project_dual_stereographic((0,0,-1),(4,2))
        self.expect(prj.publish(uv),(2,1)); self.assertEqual((face,valid),(1,True))
        q,valid=prj.unproject_dual_stereographic((2,1),1,(4,2))
        self.expect(prj.publish(q),(0,0,-1)); self.assertTrue(valid)

    @covers('GEO-14B')
    def test_chart_mask_and_seam_observations(self):
        result=prj.sample_chart(Poison(),Poison(),Poison(),chart='cubemap',map_valid=0,invalid_value=[123])
        self.assertEqual(result,{'values':[123],'valid':0,'in_bounds':False})
        faces=[scalar_image([[i+1]*2 for _ in range(2)]) for i in range(6)]
        result=prj.sample_chart(faces,(2,1),4,chart='cubemap')
        self.assertFalse(result['in_bounds']); self.assertEqual(result['valid'],1)
        result=prj.sample_chart(faces,(1,1),4,chart='cubemap')
        self.assertTrue(result['in_bounds'])

    @covers('GEO-15C')
    def test_ewa_independent_axis_boundary(self):
        source=scalar_image([[1,2],[3,4]])
        result=footprint.sample_ewa(source,(F(-1,2),F(-1,2)),((0,0),(0,0)),
                                    boundary_x='wrap',boundary_y='clamp')
        self.expect(result['values'],(2,)); self.assertFalse(result['in_bounds'])

    @covers('GEO-10B')
    def test_ffd_requires_complete_index_support(self):
        lattice=[[(0,0)]*4 for _ in range(4)]
        # At t=0, the last basis is zero but the complete index support is still required.
        self.assertFalse(deform.bspline_ffd(lattice,(2,1))[1])
        self.assertTrue(deform.bspline_ffd(lattice,(1,1))[1])

if __name__=='__main__': unittest.main(verbosity=2)
