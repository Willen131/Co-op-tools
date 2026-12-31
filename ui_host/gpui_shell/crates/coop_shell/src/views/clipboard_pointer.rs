// Purpose: Track clipboard row gestures against the visible, scrolled list geometry.
// Entry: RowPointer and HistoryViewport::compute.
// Scope: History only, independent of button hitboxes and sample row measurement.
// Ownership: Each drawer owns its pointer and last motion, never the row widgets.
// Thread: GPUI capture and layout callbacks on the UI thread.
// Failure: Ignore stale hints and clear hover without cancelling active drags.

use super::*;

#[derive(Clone, Copy, Debug, PartialEq)]
pub(super) enum RowPointer {
    Idle,
    Hover(i64, Option<panels::RowActionKind>),
    Pressed(i64, Point<Pixels>),
    Dragging,
}

impl RowPointer {
    pub(super) fn hovered(self, id: i64) -> bool {
        matches!(self, Self::Hover(row, _) if row == id)
    }

    pub(super) fn drag_active(self) -> bool {
        matches!(self, Self::Pressed(..) | Self::Dragging)
    }

    pub(super) fn release_drag(&mut self) {
        if self.drag_active() {
            *self = Self::Idle;
        }
    }

    fn move_over_rows(
        &mut self,
        ev: &MouseMoveEvent,
        last_motion: &mut Point<Pixels>,
        hit: Option<i64>,
        allow: bool,
    ) -> bool {
        let before = *self;
        let moved = std::mem::replace(last_motion, ev.position) != ev.position;
        if ev.pressed_button.is_none() {
            // Mouse-up may have gone to another window during an external drag.
            self.release_drag();
        }
        match hit {
            Some(id) if moved && ev.pressed_button.is_none() => {
                self.update_hover(id, true, allow);
            }
            Some(id) if allow && self.hovered(id) => {}
            _ => {
                self.clear_hover();
            }
        }
        before != *self
    }

    pub(super) fn clear_hover(&mut self) -> bool {
        let Self::Hover(id, _) = *self else {
            return false;
        };
        self.update_hover(id, false, true)
    }

    pub(super) fn update_action(
        &mut self,
        id: i64,
        kind: panels::RowActionKind,
        over: bool,
    ) -> bool {
        let Self::Hover(row, current) = self else {
            return false;
        };
        if *row != id || (!over && *current != Some(kind)) {
            return false;
        }
        let next = over.then_some(kind);
        std::mem::replace(current, next) != next
    }

    pub(super) fn update_hover(&mut self, id: i64, over: bool, allow: bool) -> bool {
        // A delayed leave must not erase a newer hit or cancel a pending drag.
        if self.drag_active() || (allow && !over && !self.hovered(id)) {
            return false;
        }
        let next = if !allow || !over {
            Self::Idle
        } else if self.hovered(id) {
            return false;
        } else {
            Self::Hover(id, None)
        };
        let changed = *self != next;
        *self = next;
        changed
    }
}

struct RowViewport {
    clip: gpui_kit::Bounds<Pixels>,
    content_top: Pixels,
    row_height: Pixels,
    rows: std::ops::Range<usize>,
}

impl RowViewport {
    fn hit(&self, pos: Point<Pixels>, entries: &[ClipboardEntry]) -> Option<i64> {
        if !self.clip.contains(&pos) || pos.y < self.content_top || self.row_height <= px(0.) {
            return None;
        }
        let index =
            (f32::from(pos.y - self.content_top) / f32::from(self.row_height)).floor() as usize;
        if !self.rows.contains(&index) {
            return None;
        }
        entries.get(index).map(|entry| entry.id)
    }

    fn stale_hover(
        &self,
        pointer: RowPointer,
        pos: Point<Pixels>,
        entries: &[ClipboardEntry],
    ) -> Option<i64> {
        match pointer {
            RowPointer::Hover(id, _) if self.hit(pos, entries) != Some(id) => Some(id),
            _ => None,
        }
    }
}

// GPUI also calls the row renderer with 0..1 to measure a sample. Only the
// decoration receives the actual visible range, scroll-adjusted origin and mask.
pub(super) struct HistoryViewport(pub(super) gpui_kit::WeakEntity<ClipboardDrawerView>);

impl gpui_kit::UniformListDecoration for HistoryViewport {
    fn compute(
        &self,
        rows: std::ops::Range<usize>,
        bounds: gpui_kit::Bounds<Pixels>,
        _scroll_offset: Point<Pixels>,
        row_height: Pixels,
        _count: usize,
        window: &mut Window,
        cx: &mut App,
    ) -> AnyElement {
        let viewport = RowViewport {
            clip: window.content_mask().bounds,
            content_top: bounds.top(),
            row_height,
            rows: rows.clone(),
        };
        if let Some(entity) = self.0.upgrade() {
            let view = entity.read(cx);
            // A layout or programmatic scroll can move a still-visible row
            // away from the cursor. Repaint may retire hover, never create it.
            let pos = window.mouse_position();
            let stale = viewport.stale_hover(view.pointer, pos, &view.entries);
            let mut needed = Vec::new();
            for idx in rows.clone() {
                let Some(entry) = view.entries.get(idx) else {
                    continue;
                };
                if media::is_image_kind(&entry.kind)
                    && !view.media_cache.has_thumb(entry.id)
                    && view.thumb_sched.is_supported()
                    && !view.thumb_sched.is_in_flight(entry.id)
                    && !view.thumb_sched.is_failed(entry.id)
                {
                    needed.push((idx, entry.id));
                }
            }
            let update_rows = view.thumb_sched.visible_range() != rows || !needed.is_empty();
            if stale.is_some() || update_rows {
                let weak = self.0.clone();
                window.defer(cx, move |window, cx| {
                    let _ = weak.update(cx, |this, cx| {
                        if let Some(id) = stale {
                            if window.mouse_position() == pos
                                && this.pointer.update_hover(id, false, true)
                            {
                                cx.notify();
                            }
                        }
                        if update_rows {
                            this.on_visible_rows(rows, needed, cx);
                        }
                    });
                });
            }
        }

        let drawer = self.0.clone();
        gpui_kit::canvas(
            |_, _, _| (),
            move |_, _, window, _| {
                let scroll = drawer.clone();
                window.on_mouse_event(move |_: &gpui_kit::ScrollEvent, phase, _, cx| {
                    if phase.capture() {
                        let _ = scroll.update(cx, |this, cx| {
                            if this.pointer.clear_hover() {
                                cx.notify();
                            }
                        });
                    }
                });
                window.on_mouse_event(move |ev: &MouseMoveEvent, phase, window, cx| {
                    if !phase.capture() {
                        return;
                    }
                    let _ = drawer.update(cx, |this, cx| {
                        let allow = this.history_ready()
                            && !this.in_multi_select()
                            && window.is_window_hovered()
                            && !crate::standby::is_hidden(this.window_id, cx);
                        let hit = viewport.hit(ev.position, &this.entries);
                        if this
                            .pointer
                            .move_over_rows(ev, &mut this.last_row_motion, hit, allow)
                        {
                            cx.notify();
                        }
                    });
                });
            },
        )
        .into_any_element()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn row_hover_survives_child_hits_and_drops_only_stale_hints() {
        use panels::RowActionKind::{Paste, Pin};
        use RowPointer::{Hover, Idle};
        let entries = selection_tests::sample_entries(&[10, 20, 30, 40]);
        let viewport = RowViewport {
            clip: gpui_kit::Bounds::new(
                gpui_kit::point(px(12.), px(100.)),
                gpui_kit::size(px(500.), px(140.)),
            ),
            content_top: px(13.5),
            row_height: px(72.),
            rows: 1..4,
        };
        let motion = |x, y| MouseMoveEvent {
            position: gpui_kit::point(px(x), px(y)),
            ..Default::default()
        };
        let mut pointer = Idle;
        let mut last = motion(40., 170.).position;
        let mut send = |pointer: &mut RowPointer, ev: MouseMoveEvent| {
            pointer.move_over_rows(&ev, &mut last, viewport.hit(ev.position, &entries), true)
        };
        // The first row is just a measurement sample. Row 30 is under the
        // stationary pointer on reveal, then receives an actual move.
        assert!(!send(&mut pointer, motion(40., 170.)));
        assert_eq!(pointer, Idle);
        assert!(send(&mut pointer, motion(41., 170.)));
        assert_eq!(pointer, Hover(30, None));
        assert!(pointer.update_action(30, Paste, true));
        assert!(!send(&mut pointer, motion(458., 170.)));
        assert_eq!(
            viewport.stale_hover(pointer, motion(458., 170.).position, &entries),
            None
        );
        assert_eq!(pointer, Hover(30, Some(Paste)));
        assert!(pointer.update_action(30, Pin, true));
        assert!(!pointer.update_action(30, Paste, false));
        assert!(!pointer.update_action(30, Pin, true));
        assert_eq!(pointer, Hover(30, Some(Pin)));
        let mut pressed = motion(459., 170.);
        pressed.pressed_button = Some(MouseButton::Left);
        assert!(!send(&mut pointer, pressed));
        assert_eq!(pointer, Hover(30, Some(Pin)));
        assert!(pointer.update_action(30, Pin, false));
        assert_eq!(pointer, Hover(30, None));
        assert!(send(&mut pointer, motion(12., 157.49)));
        assert_eq!(pointer, Hover(20, None));
        assert!(!pointer.update_action(30, Paste, true));
        assert!(send(&mut pointer, motion(12., 157.5)));
        assert_eq!(pointer, Hover(30, None));
        assert!(send(&mut pointer, motion(512., 157.5)));
        assert_eq!(pointer, Idle);
        assert!(!send(&mut pointer, motion(40., 99.9)));
        assert!(!send(&mut pointer, motion(40., 240.)));
        assert_eq!(pointer, Idle);
    }

    #[test]
    fn row_scroll_reopen_and_drag_require_fresh_motion() {
        use RowPointer::*;
        let entries = selection_tests::sample_entries(&[10, 20, 30]);
        let mut viewport = RowViewport {
            clip: gpui_kit::Bounds::new(Point::default(), gpui_kit::size(px(500.), px(160.))),
            content_top: px(0.),
            row_height: px(72.),
            rows: 0..3,
        };
        let mut ev = MouseMoveEvent {
            position: gpui_kit::point(px(100.), px(71.)),
            ..Default::default()
        };
        let mut last = Point::default();
        let mut pointer = Idle;
        assert!(pointer.move_over_rows(&ev, &mut last, viewport.hit(ev.position, &entries), true));
        assert!(pointer.update_action(10, panels::RowActionKind::Paste, true));
        viewport.content_top = px(-2.);
        assert_eq!(
            viewport.stale_hover(pointer, ev.position, &entries),
            Some(10)
        );
        assert!(pointer.clear_hover());
        assert_eq!(pointer, Idle);
        let hit = viewport.hit(ev.position, &entries);
        assert_eq!(hit, Some(20));
        assert!(!pointer.move_over_rows(&ev, &mut last, hit, true));
        ev.position.x += px(1.);
        assert!(pointer.move_over_rows(&ev, &mut last, hit, true));
        assert_eq!(pointer, Hover(20, None));
        assert!(!pointer.update_hover(10, false, true));
        assert!(pointer.move_over_rows(&ev, &mut last, hit, false));
        assert_eq!(pointer, Idle);
        ev.position.x += px(30.);
        last = ev.position; // A warm reveal samples the live cursor again.
        assert!(!pointer.move_over_rows(&ev, &mut last, hit, true));
        assert_eq!(pointer, Idle);
        for state in [Pressed(20, ev.position), Dragging] {
            pointer = state;
            ev.pressed_button = Some(MouseButton::Left);
            ev.position.x += px(1.);
            assert!(!pointer.move_over_rows(&ev, &mut last, hit, true));
            assert!(!pointer.clear_hover());
            assert_eq!(pointer, state);
            ev.pressed_button = None;
            assert!(pointer.move_over_rows(&ev, &mut last, hit, true));
            assert_eq!(pointer, Idle);
        }
    }
}
