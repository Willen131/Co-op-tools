# Purpose: fail-closed replay of ST01 visible inspector window identities
# Entry: python -I -B tests/stability_soak/test_faults_inspector.py
# Scope: invented HWNDs and rectangles only; no live windows, pixels or input
# Thread: serial unittest runner
# Ownership: test-local, read-only fixtures
# Failure: stale, extra, malformed or ambiguous roles cannot authorize a pick
import sys
from pathlib import Path
import unittest

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT/'scripts'), str(ROOT/'tests/stability_soak')]
import faults


class InspectorRoles(unittest.TestCase):
    host = 19
    desktop = (-1920, -120, 2560, 1440)
    # (HWND, PID, owner HWND, extended style, physical rectangle, DPI).
    shade = (81, 19, 0, 0x080800a8, desktop, 144)
    slider = (82, 19, 81, 0x08000088, (90, 90, 486, 204), 144)
    picker = (83, 19, 0, 0x88, (90, 90, 516, 612), 144)
    pair = (81, 82)

    def select(self, rows, phase, pair=(None,None), picker=None):
        return faults.inspector_target(self.host, self.desktop, rows, phase, pair, picker)

    def test_dim_requires_both_until_slider_arrives_independent_of_z_order(self):
        self.assertIsNone(self.select([], 'dim'))
        self.assertIsNone(self.select([self.shade], 'dim'))
        self.assertEqual(self.select([self.slider,self.shade], 'dim'), self.pair)

    def test_picker_with_and_without_dimmer(self):
        self.assertIsNone(self.select([], 'picker'))
        self.assertEqual(self.select([self.picker], 'picker'), 83)
        self.assertEqual(self.select([self.slider,self.picker,self.shade], 'picker', self.pair), 83)
        self.assertFalse(self.select([self.shade,self.picker], 'retired', self.pair, 83))
        self.assertTrue(self.select([self.slider,self.shade], 'retired', self.pair, 83))
        self.assertTrue(self.select([self.shade], 'retired', self.pair, 83))
        self.assertTrue(self.select([], 'retired', picker=83))

    def test_reject_unknown_or_duplicate_even_with_valid_shade_and_slider(self):
        def change(row,index,value):
            return row[:index]+(value,)+row[index+1:]
        for third in (change(self.shade,0,91),change(self.slider,0,92),
                      change(self.picker,3,0),self.shade,self.picker):
            with self.subTest(third=third), self.assertRaises(RuntimeError):
                self.select([self.shade,self.slider,third], 'dim')

    def test_reject_shade_spoof(self):
        invalid = [self.shade[:3]+(self.shade[3] & ~bit,)+self.shade[4:]
                   for bit in (0x80000, 0x8, 0x20, 0x08000000, 0x80)]
        invalid += [(81,19,0,self.shade[3],(-1919,-120,2561,1440),144),
                    (81,20,0,self.shade[3],self.desktop,144),
                    (81,19,94,self.shade[3],self.desktop,144)]
        for impostor in invalid:
            with self.subTest(row=impostor), self.assertRaises(RuntimeError):
                self.select([self.slider,impostor], 'dim')

    def test_reject_wrong_slider_owner_dpi_geometry_and_styles(self):
        for slider in [(82,19,80,*self.slider[3:]), (*self.slider[:2],0,*self.slider[3:]),
                       (*self.slider[:4],(90,90,485,204),144), (*self.slider[:5],96),
                       (*self.slider[:3],self.slider[3]|0x20,*self.slider[4:]),
                       (*self.slider[:3],0x88,*self.slider[4:])]:
            with self.subTest(slider=slider), self.assertRaises(RuntimeError):
                self.select([self.shade,slider], 'dim')

    def test_reject_fully_offscreen_and_edge_only_huds(self):
        left,top,right,bottom = self.desktop
        for original,phase in ((self.slider,'dim'),(self.picker,'picker')):
            w,h = original[4][2]-original[4][0],original[4][3]-original[4][1]
            for x,y in ((left-w-1,top+1),(left-w,top+1),
                        (right+1,top+1),(right,top+1),
                        (left+1,top-h-1),(left+1,top-h),
                        (left+1,bottom+1),(left+1,bottom)):
                row = (*original[:4],(x,y,x+w,y+h),original[5])
                known = self.pair if phase=='dim' else (None,None)
                rows = [self.shade,row] if phase=='dim' else [row]
                with self.subTest(phase=phase,rect=row[4]), self.assertRaises(RuntimeError):
                    self.select(rows,phase,known)

    def test_hud_at_negative_desktop_origin_and_partial_overlap(self):
        left,top,_,_ = self.desktop
        for x,y in ((left,top),(left-1,top-1)):
            slider = (*self.slider[:4],(x,y,x+396,y+114),144)
            picker = (*self.picker[:4],(x,y,x+426,y+522),144)
            self.assertEqual(self.select([self.shade,slider],'dim'),self.pair)
            self.assertEqual(self.select([self.shade,slider,picker],'picker',self.pair),83)

    def test_changed_window_identity_never_qualifies(self):
        for rows, phase in (([self.shade], 'picker'), ([self.slider], 'retired'),
                            ([self.shade,(92,*self.slider[1:])], 'retired'),
                            ([self.shade,self.slider,(93,*self.picker[1:])], 'retired'),
                            ([self.shade,self.slider,self.picker,(93,*self.picker[1:])], 'picker')):
            with self.subTest(rows=rows,phase=phase), self.assertRaises(RuntimeError):
                self.select(rows, phase, self.pair, 83)


if __name__ == '__main__':
    unittest.main()
