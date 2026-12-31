# Purpose: prove accelerated WU02 pixel validation preserves its original predicate.
# Entry: python -B -I tests/ux_capture/test_c17_pixel_equivalence.py
# Scope: synthetic image arrays; no GUI, input, clipboard or output files.
# Thread: synchronous pure array tests only.
# Ownership: synthetic in-memory original and optimized ROI fixtures.
# Failure: reject any pixel predicate difference or input mutation.
import sys
import unittest
from pathlib import Path
import numpy as np

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE),str(HERE.parent/'stability_soak')]
import fixtures


def reference_gray(p, step):
    return p[5:-5:step,5:-5:step,:3].astype(np.int16).sum(axis=2,dtype=np.int16)//3


def reference_usable(frame, base):
    # Frozen original predicate; preserve sum dtype, floor division, ROI and thresholds.
    if frame.shape!=base.shape or min(frame.shape[:2])<16:
        return False
    step=max(1,min(frame.shape[:2])//450)
    a,b=(reference_gray(p,step) for p in (frame,base))
    changed=abs(a-b)>12
    def strokes(a,b,changed):
        edge=(abs(np.diff(a))>28)&(abs(np.diff(b))<=28)
        edge &= changed[:,:-1] | changed[:,1:]
        interior=edge[2:-2] & ~(edge[:-4] & edge[4:])
        return np.count_nonzero(interior)>=24 and np.count_nonzero(interior.sum(axis=1)>=3)>=5
    return bool(changed.sum()>60 and strokes(a,b,changed) and strokes(a.T,b.T,changed.T))


def strokes(shape=(200,240,4), ink=240, color=24, step=1):
    base=np.full(shape,color,dtype=np.uint8)
    image=base.copy()
    for y in range(20,120,10):
        for x in range(20,150,13):
            image[y*step:(y+3)*step,x*step:(x+3)*step,:3]=ink
    # Alpha is deliberately different: it must never change the predicate.
    if shape[2]>=4:
        image[...,3]=123
    return image,base


class PixelEquivalence(unittest.TestCase):
    def assert_usable_equal(self,frame,base):
        self.assertEqual(fixtures.usable(frame,base),reference_usable(frame,base))

    def test_uint8_gray_exact_sum_and_stride(self):
        self.assertTrue(hasattr(fixtures,'_gray_roi'),'missing exact uint8 grayscale helper')
        rng=np.random.default_rng(17)
        for shape in ((16,16,3),(52,868,4),(822,1243,4),(905,1292,4),(19,31,5)):
            p=rng.integers(0,256,size=shape,dtype=np.uint8)
            for source in (p,p[::-1,::-1],p[:,::2]):
                for step in (1,2,3):
                    before=source.copy()
                    expected=reference_gray(source,step)
                    actual=fixtures._gray_roi(source,step)
                    self.assertEqual(actual.dtype,expected.dtype)
                    np.testing.assert_array_equal(actual,expected)
                    np.testing.assert_array_equal(source,before)

    def test_channel_sum_boundaries_and_alpha(self):
        self.assertTrue(hasattr(fixtures,'_gray_roi'))
        triples=np.array([[0,0,0,255],[0,1,1,255],[0,1,2,0],
                          [255,255,255,0],[255,255,254,255],[1,254,255,255]],dtype=np.uint8)
        p=np.tile(triples,(16,5,1))
        np.testing.assert_array_equal(fixtures._gray_roi(p,1),reference_gray(p,1))
        before=p.copy()
        p[...,3]=255-p[...,3]
        np.testing.assert_array_equal(fixtures._gray_roi(p,1),reference_gray(before,1))

    def test_non_uint8_and_short_channel_fallback(self):
        rng=np.random.default_rng(19)
        for dtype in (np.uint16,np.int16,np.int32,np.float32,np.float64):
            frame=rng.integers(-1000,1000,size=(83,113,4)).astype(dtype)
            if np.issubdtype(dtype,np.floating): frame+=.75
            base=frame[:,::-1].copy()
            np.testing.assert_array_equal(fixtures._gray_roi(frame,1),reference_gray(frame,1))
            self.assert_usable_equal(frame,base)
        for c in (0,1,2):
            p=rng.integers(0,256,size=(35,41,c),dtype=np.uint8)
            np.testing.assert_array_equal(fixtures._gray_roi(p,1),reference_gray(p,1))
            self.assert_usable_equal(p,p.copy())

    def test_render_like_positive_and_step_two(self):
        for step,shape in ((1,(200,240,4)),(2,(902,960,4))):
            frame,base=strokes(shape=shape,step=step)
            self.assertTrue(reference_usable(frame,base))
            self.assert_usable_equal(frame,base)

    def test_stale_solid_panel_and_outline_are_negative(self):
        base=np.full((200,240,4),24,dtype=np.uint8)
        for kind in ('stale','solid','outline','alpha'):
            frame=base.copy()
            if kind=='solid': frame[20:180,20:220,:3]=240
            elif kind=='outline':
                frame[20:23,20:220,:3]=240
                frame[177:180,20:220,:3]=240
                frame[20:180,20:23,:3]=240
                frame[20:180,217:220,:3]=240
            elif kind=='alpha': frame[...,3]=255
            self.assertFalse(reference_usable(frame,base),kind)
            self.assert_usable_equal(frame,base)

    def test_original_strict_thresholds(self):
        for delta in (11,12,13,27,28,29,30,231):
            frame,base=strokes(ink=24+delta)
            self.assertEqual(reference_usable(frame,base),delta>28)
            self.assert_usable_equal(frame,base)

    def test_random_images_and_size_rejections(self):
        rng=np.random.default_rng(21)
        for h,w in ((15,30),(16,16),(52,868),(720,480),(920,1000)):
            a=rng.integers(0,256,size=(h,w,4),dtype=np.uint8)
            b=rng.integers(0,256,size=a.shape,dtype=np.uint8)
            self.assert_usable_equal(a,b)
            self.assert_usable_equal(a,a)
            self.assert_usable_equal(a[:,1:],b)


if __name__=='__main__':
    unittest.main()
