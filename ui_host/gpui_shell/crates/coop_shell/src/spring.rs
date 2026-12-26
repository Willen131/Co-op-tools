// Purpose: 120Hz VSync on-demand sleeping spring solver with reduced-motion support.
// Entry: Spring1D, NavElasticIndicator.
// Scope: L5 ui_host/gpui_shell physics-driven micro-interactions.
// Ownership: Zero-allocation animation state owned by GPUI views.
// Thread: UI-Thread driven via window.on_next_frame only while !is_settled().
// Failure: Clamps dt to [1/240s, 1/30s] to guarantee stability under frame drops.

pub const TARGET_VSYNC_HZ: f32 = 120.0;
pub const NAV_INDICATOR_SETTLE_MS: u32 = 340;
pub const BUTTON_PRESS_MS: u32 = 60;
pub const BUTTON_RELEASE_MS: u32 = 300;
pub const BUTTON_PRESS_SCALE: f32 = 0.97;

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Spring1D {
    pub value: f32,
    pub velocity: f32,
    pub target: f32,
    pub stiffness: f32,
    pub damping: f32,
    pub epsilon: f32,
}

impl Spring1D {
    pub fn new(initial: f32, stiffness: f32, damping: f32) -> Self {
        Self {
            value: initial,
            velocity: 0.0,
            target: initial,
            stiffness,
            damping,
            epsilon: 0.001,
        }
    }

    /// 340ms elastic nav indicator spring (slight lively stretch, clean settle).
    pub fn nav_indicator(initial_y: f32) -> Self {
        Self::new(initial_y, 340.0, 29.0)
    }

    /// 300ms tactile button release spring.
    pub fn button_scale() -> Self {
        Self::new(1.0, 420.0, 32.0)
    }

    pub fn set_target(&mut self, target: f32, reduced_motion: bool) {
        self.target = target;
        if reduced_motion {
            self.value = target;
            self.velocity = 0.0;
        }
    }

    pub fn is_settled(&self) -> bool {
        (self.value - self.target).abs() <= self.epsilon && self.velocity.abs() <= self.epsilon
    }

    /// Advance spring by dt seconds (clamped for stability). Returns true while active.
    pub fn step(&mut self, dt_secs: f32, reduced_motion: bool) -> bool {
        if reduced_motion {
            self.value = self.target;
            self.velocity = 0.0;
            return false;
        }
        if self.is_settled() {
            self.value = self.target;
            self.velocity = 0.0;
            return false;
        }
        let dt = dt_secs.clamp(1.0 / 240.0, 1.0 / 30.0);
        // Semi-implicit Euler in two substeps for crisp 120Hz accuracy.
        let sub_dt = dt * 0.5;
        for _ in 0..2 {
            let force = -self.stiffness * (self.value - self.target);
            let damping_force = -self.damping * self.velocity;
            self.velocity += (force + damping_force) * sub_dt;
            self.value += self.velocity * sub_dt;
        }
        if self.is_settled() {
            self.value = self.target;
            self.velocity = 0.0;
            false
        } else {
            true
        }
    }
}

/// Positions are the top of the resting indicator at either end of the bar.
/// Keeping both ends lets a quick second click retarget the in-flight shape.
#[derive(Debug, Clone, Copy)]
pub struct NavElasticIndicator {
    start: (f32, f32),
    target: f32,
    base_height: f32,
    progress: f32,
}

/// Invert the time coordinate before evaluating cubic-bezier(.16, 1, .3, 1).
fn fluent_ease(time: f32) -> f32 {
    if time <= 0.0 || time >= 1.0 {
        return time.clamp(0.0, 1.0);
    }
    let (mut low, mut high) = (0.0, 1.0);
    for _ in 0..18 {
        let t = (low + high) * 0.5;
        let u = 1.0 - t;
        let x = t * (0.48 * u * u + 0.9 * u * t + t * t);
        if x < time {
            low = t;
        } else {
            high = t;
        }
    }
    let u = 1.0 - (low + high) * 0.5;
    1.0 - u * u * u
}

impl NavElasticIndicator {
    pub fn new(initial_top: f32, base_height: f32) -> Self {
        Self {
            start: (initial_top, initial_top),
            target: initial_top,
            base_height,
            progress: 1.0,
        }
    }

    pub fn move_to(&mut self, target_top: f32, reduced_motion: bool) {
        if self.target == target_top && !reduced_motion {
            return;
        }
        self.start = self.ends();
        self.target = target_top;
        self.progress = if reduced_motion || self.start == (target_top, target_top) {
            1.0
        } else {
            0.0
        };
    }

    pub fn step(&mut self, dt_secs: f32, reduced_motion: bool) -> bool {
        self.progress = if reduced_motion {
            1.0
        } else {
            (self.progress + dt_secs.max(0.0) * 1000.0 / NAV_INDICATOR_SETTLE_MS as f32).min(1.0)
        };
        self.is_active()
    }

    pub fn is_active(&self) -> bool {
        self.progress < 1.0
    }

    fn ends(&self) -> (f32, f32) {
        if !self.is_active() {
            return (self.target, self.target);
        }
        let (top, bottom) = self.start;
        let lead = fluent_ease(self.progress * 2.0);
        let tail = fluent_ease(self.progress * 2.0 - 1.0);
        // Retargeting within the existing span collapses both ends inward.
        let a = if self.target < top { lead } else { tail };
        let b = if self.target > bottom { lead } else { tail };
        (top + (self.target - top) * a, bottom + (self.target - bottom) * b)
    }

    pub fn geometry(&self) -> (f32, f32) {
        let (top, bottom) = self.ends();
        (top, self.base_height + (bottom - top).max(0.0))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn indicator_extends_then_contracts_in_either_direction() {
        let mut bar = NavElasticIndicator::new(11.0, 16.0);
        for end in [289.0, 11.0] {
            bar.move_to(end, false);
            assert!(bar.step(0.170, false));
            assert_eq!(bar.geometry(), (11.0, 294.0));
            assert!(!bar.step(0.170, false));
            assert_eq!(bar.geometry(), (end, 16.0));
        }
    }

    #[test]
    fn indicator_preserves_shape_on_retarget_and_respects_reduced_motion() {
        let mut bar = NavElasticIndicator::new(11.0, 16.0);
        bar.move_to(289.0, false);
        bar.step(0.080, false);
        let before = bar.geometry();
        bar.move_to(89.0, false);
        assert_eq!(bar.geometry(), before);
        assert!(!bar.step(0.01, true));
        assert_eq!(bar.geometry(), (89.0, 16.0));
    }
}
