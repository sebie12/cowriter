//! Motion shared by the screens: the CSS easing curves `styles.css` uses, and
//! the reduced-motion setting read from the system (`prefers-reduced-motion`).
//! GPUI's `with_animation` already shows a still frame when `App::reduce_motion`
//! is set; hand-driven animations check it themselves.

use std::time::Duration;

use gpui_kit::{Animation, AnimationExt as _, App, ElementId, IntoElement, ParentElement as _, Styled as _, div, px};

/// `ease-out`.
pub const EASE_OUT: Bezier = Bezier(0., 0., 0.58, 1.);
/// `cubic-bezier(0.22, 1, 0.36, 1)`: popovers, tooltips, the sidebar.
pub const EASE_OUT_QUICK: Bezier = Bezier(0.22, 1., 0.36, 1.);
/// `cubic-bezier(0.16, 1, 0.3, 1)`: the source preview and its page mark.
pub const EASE_OUT_EXPO: Bezier = Bezier(0.16, 1., 0.3, 1.);

/// A CSS `cubic-bezier(x1, y1, x2, y2)` timing function.
#[derive(Clone, Copy, Debug)]
pub struct Bezier(pub f32, pub f32, pub f32, pub f32);

impl Bezier {
    /// The eased progress at time `t` (0 to 1).
    pub fn at(self, t: f32) -> f32 {
        let Bezier(x1, y1, x2, y2) = self;
        let t = t.clamp(0., 1.);
        let curve = |a: f32, b: f32, s: f32| {
            let r = 1. - s;
            3. * r * r * s * a + 3. * r * s * s * b + s * s * s
        };
        let slope = |a: f32, b: f32, s: f32| {
            let r = 1. - s;
            3. * r * r * a + 6. * r * s * (b - a) + 3. * s * s * (1. - b)
        };
        // Newton's method on x(s) = t, falling back to bisection where the slope is flat.
        let mut s = t;
        for _ in 0..8 {
            let error = curve(x1, x2, s) - t;
            if error.abs() < 1e-5 {
                return curve(y1, y2, s);
            }
            let d = slope(x1, x2, s);
            if d.abs() < 1e-6 {
                break;
            }
            s = (s - error / d).clamp(0., 1.);
        }
        let (mut low, mut high) = (0f32, 1f32);
        s = t;
        for _ in 0..30 {
            let x = curve(x1, x2, s);
            if (x - t).abs() < 1e-5 {
                break;
            }
            if x < t {
                low = s;
            } else {
                high = s;
            }
            s = (low + high) / 2.;
        }
        curve(y1, y2, s)
    }

    /// A one-shot GPUI animation of `ms` with this curve.
    pub fn animation(self, ms: u64) -> Animation {
        Animation::new(Duration::from_millis(ms)).with_easing(move |t| self.at(t))
    }
}

/// A popover or menu appearing (`sidebar-popover-in`): it fades in while
/// settling 4 px down into place, over 160 ms.
pub fn pop_in(id: impl Into<ElementId>, element: impl IntoElement + 'static) -> impl IntoElement {
    slide_in(id, element, 160, EASE_OUT_QUICK, 0., -4.)
}

/// Fades `element` in over `ms` while it moves from (`dx`, `dy`) px into place.
pub fn slide_in(
    id: impl Into<ElementId>,
    element: impl IntoElement + 'static,
    ms: u64,
    curve: Bezier,
    dx: f32,
    dy: f32,
) -> impl IntoElement {
    div().relative().child(element).with_animation(id, curve.animation(ms), move |this, t| {
        this.opacity(t).left(px(dx * (1. - t))).top(px(dy * (1. - t)))
    })
}

/// Reads the system's "reduce motion" setting into GPUI. `COWRITER_REDUCE_MOTION=1`
/// (or `0`) overrides it.
pub fn init(cx: &mut App) {
    cx.set_reduce_motion(system_reduces_motion());
}

fn system_reduces_motion() -> bool {
    if let Ok(value) = std::env::var("COWRITER_REDUCE_MOTION") {
        return !matches!(value.trim(), "" | "0" | "false");
    }
    let output = |program: &str, args: &[&str]| {
        std::process::Command::new(program)
            .args(args)
            .output()
            .ok()
            .filter(|output| output.status.success())
            .map(|output| String::from_utf8_lossy(&output.stdout).trim().to_owned())
    };
    if cfg!(target_os = "macos") {
        output("defaults", &["read", "com.apple.universalaccess", "reduceMotion"]).as_deref() == Some("1")
    } else if cfg!(target_os = "linux") {
        // GNOME's switch, which GTK and browsers read for `prefers-reduced-motion`.
        output("gsettings", &["get", "org.gnome.desktop.interface", "enable-animations"]).as_deref() == Some("false")
    } else {
        false
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn curves_start_and_end_in_place() {
        for curve in [EASE_OUT, EASE_OUT_QUICK, EASE_OUT_EXPO] {
            assert!(curve.at(0.).abs() < 1e-3);
            assert!((curve.at(1.) - 1.).abs() < 1e-3);
        }
    }

    #[test]
    fn ease_out_matches_css() {
        // Values from the CSS spec's ease-out curve.
        assert!((EASE_OUT.at(0.5) - 0.684).abs() < 0.01);
        assert!((EASE_OUT.at(0.25) - 0.37).abs() < 0.02);
        // Linear stays linear.
        assert!((Bezier(0., 0., 1., 1.).at(0.3) - 0.3).abs() < 1e-3);
        // The quick curves are well past halfway early on.
        assert!(EASE_OUT_QUICK.at(0.3) > 0.7);
    }
}
