# Purpose: exercise full-desktop F1 lens recognition at four physical DPIs.
# Entry: python -B -I tests/ux_capture/test_c21_f1_magnifier.py
# Scope: synthetic frozen desktop, full selection outline and HUD lens in memory.
# Thread: synchronous; no window, input, clipboard or process interactions.
# Ownership: local RGB rasters converted to the capture path's BGR channel order.
# Failure: reject stale/outline/partial frames, accept correctly scaled complete cards.
import sys
import unittest
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / 'stability_soak')]
import fixtures
from visual import THEMES

ACCENT = 0xc96442
DPIS = (96, 120, 144, 192)


def bgr(image):
    return np.asarray(image.convert('RGB'))[:, :, ::-1]


def full_selection(base, accent=ACCENT):
    frame = base.copy()
    ImageDraw.Draw(frame).rectangle((0, 0, frame.width - 1, frame.height - 1),
                                    outline=f'#{accent:06x}', width=2)
    return frame


def lens_frame(base, dpi, phase, accent=ACCENT, cut=0, missing=None, pointer=None):
    # Hud::drawLens: 212x192 DIP rounded 96%-opaque plate, enlarged 11x11
    # frozen pixels, 3-DIP dark/1-DIP accent crosshair, three text rows.
    scale, ss = dpi / 96, 4
    w, h = round(212 * scale), round(192 * scale)
    x, y = 800 + phase, 256 + (7 - phase)
    if pointer is None:
        px, py = x - round(20 * scale), y - round(20 * scale)
    else:
        px, py = pointer
        def place(p, span, limit):
            gap = round(20 * scale)
            pos = p + gap if p + gap + span <= limit else p - gap - span
            return min(max(0, pos), max(0, limit - span))
        x, y = place(px, w, base.width), place(py, h, base.height)
    lens = Image.new('RGBA', (212 * ss, 192 * ss))
    def rect(*v):
        return tuple(ss * n for n in v)
    draw = ImageDraw.Draw(lens)
    draw.rounded_rectangle((0, 0, 212 * ss - 1, 192 * ss - 1),
                           radius=9 * ss, fill=(35, 34, 32, 245))
    if missing != 'empty':
        zoom = Image.new('RGB', (11, 11))
        zoom.putdata([base.getpixel((min(max(0, px + dx), base.width - 1),
                                     min(max(0, py + dy), base.height - 1)))
                      for dy in range(-5, 6) for dx in range(-5, 6)])
        if missing == 'zoom-solid':
            draw.rectangle(rect(51, 8, 161, 118), fill='#232220')
        elif missing == 'zoom-wrong':
            draw.rectangle(rect(51, 8, 161, 118), fill='#eeb359')
        elif missing != 'zoom':
            lens.paste(zoom.resize((110 * ss, 110 * ss), Image.Resampling.NEAREST), rect(51, 8))
        if missing != 'center':
            for color, width in (('#111111', 3), (f'#{accent:06x}', 1)):
                for i, arm in enumerate(((51, 63, 101, 63), (111, 63, 161, 63),
                                         (106, 8, 106, 58), (106, 68, 106, 118))):
                    if missing != f'arm{i}':
                        draw.line(rect(*arm), fill=color, width=width * ss)
                draw.rectangle(rect(101, 58, 111, 68), outline=color, width=width * ss)
        font = ImageFont.load_default(10 * ss)
        for yy, label in ((134, '1600 x 900     #2385C1'), (156, 'RGB 35, 133, 193')):
            draw.text(rect(106, yy), label, font=font, fill='#d4d1cc', anchor='mm')
        if missing == 'hint-strip':
            draw.rectangle(rect(24, 171, 188, 184), fill='#9e9b95')
        elif missing != 'hint':
            hint = 'C Copy    Shift HEX/RGB' if phase % 2 else 'COPY / HEX / RGB'
            draw.text(rect(106, 178), hint, font=font, fill='#9e9b95', anchor='mm')
    card = lens.resize((w, h), Image.Resampling.LANCZOS)
    card = card.crop((0, 0, w, h - round(cut * scale)))
    frame = full_selection(base, accent)
    frame.paste(card, (x, y), card)
    return frame


class MagnifierDpiTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # A deterministic varied freeze surface, never a host screenshot.
        cls.base = fixtures.pattern(1600, 900, 1)
        cls.base_bgr = bgr(cls.base)

    def detected(self, frame, dpi, accent=ACCENT):
        return fixtures.scene_content('f1', bgr(frame), self.base_bgr, dpi, accent)

    def test_complete_lens_across_themes_dpi_and_grid_phases(self):
        for theme, (accent, _) in THEMES.items():
            for dpi in DPIS:
                for phase in range(8):
                    with self.subTest(theme=theme, dpi=dpi, phase=phase):
                        self.assertTrue(self.detected(lens_frame(self.base, dpi, phase, accent), dpi, accent))

    def test_incomplete_or_stale_full_selection_is_rejected(self):
        for theme, (accent, _) in THEMES.items():
            for dpi in DPIS:
                for name, frame in [('stale', self.base), ('outline', full_selection(self.base, accent)),
                                    ('cut', lens_frame(self.base, dpi, 3, accent, cut=40))]:
                    with self.subTest(theme=theme, dpi=dpi, case=name):
                        self.assertFalse(self.detected(frame, dpi, accent))

    def test_full_sized_card_needs_crosshair_arms_and_hint_strokes(self):
        for theme, (accent, _) in THEMES.items():
            for dpi in DPIS:
                for case in ('empty', 'center', 'arm0', 'arm1', 'arm2', 'arm3', 'hint', 'hint-strip'):
                    with self.subTest(theme=theme, dpi=dpi, case=case):
                        self.assertFalse(self.detected(lens_frame(self.base, dpi, 3, accent, missing=case),
                                                       dpi, accent))

    def test_missing_or_unrelated_zoom_and_real_same_color(self):
        # Cover every plausible source side and the lens destination with
        # one of the real synthetic colors. A correct opaque magnified
        # pixel can equal the baseline at its destination.
        base = self.base.copy()
        ImageDraw.Draw(base).rectangle((560, 175, 1400, 780), fill='#2385c1')
        ref = bgr(base)
        for theme, (accent, _) in THEMES.items():
            for dpi in DPIS:
                for case in ('zoom', 'zoom-solid', 'zoom-wrong', None):
                    with self.subTest(theme=theme, dpi=dpi, case=case):
                        pixels = bgr(lens_frame(base, dpi, 3, accent, missing=case))
                        self.assertEqual(fixtures.scene_content('f1', pixels, ref, dpi, accent), case is None)

    def test_edge_source_repeats_nearest_frozen_texel(self):
        for theme, (accent, _) in THEMES.items():
            for dpi in DPIS:
                for point in ((0, 0), (self.base.width - 1, 0),
                              (0, self.base.height - 1), (self.base.width - 1, self.base.height - 1)):
                    with self.subTest(theme=theme, dpi=dpi, pointer=point):
                        self.assertTrue(self.detected(lens_frame(self.base, dpi, 3, accent, pointer=point),
                                                      dpi, accent))

    def test_correct_lens_with_incomplete_accent_outline_is_rejected(self):
        frame = lens_frame(self.base, 120, 7)
        ImageDraw.Draw(frame).line((0, 0, 400, 0), fill='white')
        self.assertFalse(self.detected(frame, 120))


if __name__ == '__main__':
    unittest.main()
