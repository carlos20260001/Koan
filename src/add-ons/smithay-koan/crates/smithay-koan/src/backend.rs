//! The one Koan output: a `wl_output` (and xdg-output) standing for
//! app_server's screen.
//!
//! app_server sends its mode and scale with `KOAN_CMD_OUTPUT_MODE`; before
//! the event loop exists `koan_server_set_output_dimensions()` sets them
//! directly. Clients render at the output's scale, so the frames Koan
//! composes reach app_server at the screen's density.

use std::sync::Mutex;

use smithay::{
    output::{Mode, Output, PhysicalProperties, Scale, Subpixel},
    reexports::wayland_server::DisplayHandle,
    utils::Transform,
};

use crate::server::KoanState;

/// What app_server last said about its screen.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct OutputMode {
    /// Framebuffer pixels.
    pub width: i32,
    pub height: i32,
    /// mHz; 0 is taken as 60 Hz.
    pub refresh_mhz: i32,
    /// Logical scale, at least 1.
    pub scale: f32,
}

impl OutputMode {
    pub const DEFAULT: OutputMode = OutputMode {
        width: 1920,
        height: 1080,
        refresh_mhz: 60_000,
        scale: 1.0,
    };

    pub fn refresh(&self) -> i32 {
        if self.refresh_mhz > 0 {
            self.refresh_mhz
        } else {
            60_000
        }
    }

    /// The exact scale, at least 1.
    pub fn exact_scale(&self) -> f64 {
        if self.scale.is_finite() && self.scale > 1.0 {
            f64::from(self.scale)
        } else {
            1.0
        }
    }

    /// `wl_output.scale`: the scale rounded up.
    pub fn integer_scale(&self) -> i32 {
        self.exact_scale().ceil() as i32
    }

    /// How long to wait before answering frame callbacks.
    pub fn frame_interval_ms(&self) -> u64 {
        (1_000_000 / i64::from(self.refresh())).clamp(1, 1000) as u64
    }
}

static MODE: Mutex<OutputMode> = Mutex::new(OutputMode::DEFAULT);

pub fn mode() -> OutputMode {
    *MODE.lock().unwrap()
}

/// Record a new mode; false when the values are unusable.
pub fn set_mode(mode: OutputMode) -> bool {
    if mode.width <= 0 || mode.height <= 0 {
        return false;
    }
    *MODE.lock().unwrap() = mode;
    true
}

pub fn create_output(dh: &DisplayHandle) -> Output {
    let output = Output::new(
        "Koan-1".into(),
        PhysicalProperties {
            size: (0, 0).into(),
            subpixel: Subpixel::Unknown,
            make: "Koan".into(),
            model: "app_server".into(),
            serial_number: String::new(),
        },
    );
    output.create_global::<KoanState>(dh);
    apply_mode(&output, mode());
    output
}

/// Tell the output's clients the mode and scale.
pub fn apply_mode(output: &Output, mode: OutputMode) {
    let smithay_mode = Mode {
        size: (mode.width, mode.height).into(),
        refresh: mode.refresh(),
    };
    output.change_current_state(
        Some(smithay_mode),
        Some(Transform::Normal),
        Some(Scale::Fractional(mode.exact_scale())),
        Some((0, 0).into()),
    );
    output.set_preferred(smithay_mode);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn scales() {
        let mut m = OutputMode::DEFAULT;
        assert_eq!((m.exact_scale(), m.integer_scale()), (1.0, 1));
        m.scale = 1.25;
        assert_eq!((m.exact_scale(), m.integer_scale()), (1.25, 2));
        m.scale = 0.5;
        assert_eq!(m.exact_scale(), 1.0);
        m.scale = f32::NAN;
        assert_eq!(m.exact_scale(), 1.0);
        m.refresh_mhz = 0;
        assert_eq!(m.frame_interval_ms(), 16);
        m.refresh_mhz = 144_000;
        assert_eq!(m.frame_interval_ms(), 6);
    }
}
