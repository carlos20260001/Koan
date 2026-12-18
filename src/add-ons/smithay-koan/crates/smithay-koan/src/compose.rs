//! Composing a surface tree into one frame for app_server.
//!
//! A native window shows one bitmap, so a toplevel's or popup's whole
//! tree (subsurfaces, viewports, buffer scales) is drawn by Smithay's
//! pixman renderer into a premultiplied ARGB8888 frame from the frame
//! pool, at the output scale. This replaces wlroots-koan's hand-written
//! blitter.

use std::os::fd::OwnedFd;

use smithay::{
    backend::allocator::{Buffer as _, Fourcc, Modifier},
    backend::renderer::{
        Bind, Color32F, Frame as _, Renderer, TextureFilter,
        element::{
            Kind,
            surface::{WaylandSurfaceRenderElement, render_elements_from_surface_tree},
        },
        pixman::PixmanRenderer,
        utils::{RendererSurfaceStateUserData, draw_render_elements, with_renderer_surface_state},
    },
    desktop::utils::bbox_from_surface_tree,
    reexports::{
        pixman::{FormatCode, Image},
        wayland_server::{Resource, protocol::wl_surface::WlSurface},
    },
    utils::{Logical, Physical, Rectangle, Size, Transform},
    wayland::{
        compositor::{TraversalAction, get_children, with_states, with_surface_tree_downward},
        dmabuf::get_dmabuf,
        shell::xdg::SurfaceCachedState,
    },
};

use crate::frame::FrameBuf;

/// DRM_FORMAT_ARGB8888: what pixman's a8r8g8b8 is on little-endian.
pub const DRM_FORMAT_ARGB8888: u32 = u32::from_le_bytes(*b"AR24");

/// A composed frame: Koan-owned pixels and how to read them.
pub struct Frame {
    pub buf: FrameBuf,
    pub width: i32,
    pub height: i32,
    pub stride: i32,
    pub scale: f32,
}

/// A client's dmabuf shown as the window's frame as it is, without
/// composing: app_server's GPU pass samples it (zero copy).
pub struct DmabufFrame {
    /// Which held buffer this is (`KOAN_CMD_BUFFER_RELEASED`); the server
    /// numbers them.
    pub id: u64,
    pub fd: OwnedFd,
    pub width: i32,
    pub height: i32,
    pub stride: i32,
    pub offset: u32,
    pub format: u32,
    pub scale: f32,
}

/// The dmabuf of `root` when it alone is the window's frame: one surface
/// (no subsurfaces), its buffer exactly `content` at `scale` (no crop, no
/// transform, nothing around it), linear, one plane, a format app_server's
/// overlays sample. None otherwise, or with `VOS_WAYLAND_ZERO_COPY=0`:
/// the tree is composed.
pub fn direct_dmabuf(
    root: &WlSurface,
    content: Rectangle<i32, Logical>,
    scale: f64,
) -> Option<DmabufFrame> {
    if std::env::var_os("VOS_WAYLAND_ZERO_COPY").is_some_and(|v| v == "0") {
        return None;
    }
    if content.loc.x != 0 || content.loc.y != 0 || !get_children(root).is_empty() {
        return None;
    }
    let (width, height) = pixel_size(content.size, scale);
    with_renderer_surface_state(root, |state| {
        if state.buffer_transform() != Transform::Normal {
            return None;
        }
        let view = state.view()?;
        let buffer_size = state.buffer_size()?;
        let whole = view.src.loc.x.abs() < 0.01
            && view.src.loc.y.abs() < 0.01
            && (view.src.size.w - f64::from(buffer_size.w)).abs() < 0.01
            && (view.src.size.h - f64::from(buffer_size.h)).abs() < 0.01;
        if !whole || view.dst != content.size || view.offset.x != 0 || view.offset.y != 0 {
            return None;
        }
        let dmabuf = get_dmabuf(state.buffer()?).ok()?;
        let size = dmabuf.size();
        let format = dmabuf.format();
        let sampled = matches!(
            format.code,
            Fourcc::Argb8888 | Fourcc::Xrgb8888 | Fourcc::Abgr8888 | Fourcc::Xbgr8888
        );
        if size.w != width
            || size.h != height
            || dmabuf.num_planes() != 1
            || format.modifier != Modifier::Linear
            || !sampled
        {
            return None;
        }
        Some(DmabufFrame {
            id: 0,
            fd: dmabuf.handles().next()?.try_clone_to_owned().ok()?,
            width,
            height,
            stride: i32::try_from(dmabuf.strides().next()?).ok()?,
            offset: dmabuf.offsets().next()?,
            format: format.code as u32,
            scale: scale as f32,
        })
    })
    .flatten()
}

/// The content box of a popup (or any xdg surface) in its root's
/// coordinates, as Smithay's `Window::geometry()`: the window geometry
/// the client set, clamped to the tree's bounding box, else the box.
pub fn content_box(root: &WlSurface) -> Rectangle<i32, Logical> {
    let bbox = bbox_from_surface_tree(root, (0, 0));
    with_states(root, |states| {
        states
            .cached_state
            .get::<SurfaceCachedState>()
            .current()
            .geometry
            .and_then(|geometry| geometry.intersection(bbox))
    })
    .unwrap_or(bbox)
}

/// Pixel size of a logical box at `scale`.
pub fn pixel_size(size: Size<i32, Logical>, scale: f64) -> (i32, i32) {
    (
        (f64::from(size.w) * scale).round() as i32,
        (f64::from(size.h) * scale).round() as i32,
    )
}

/// Draw the tree of `root` so that `content` (root-surface coordinates)
/// fills the frame. None when the box is empty or memory or the renderer
/// fails.
pub fn compose(
    renderer: &mut PixmanRenderer,
    root: &WlSurface,
    content: Rectangle<i32, Logical>,
    scale: f64,
) -> Option<Frame> {
    let (width, height) = pixel_size(content.size, scale);
    if width <= 0 || height <= 0 {
        return None;
    }
    let stride = width.checked_mul(4)?;
    let mut buf = FrameBuf::alloc(usize::try_from(stride).ok()? * usize::try_from(height).ok()?)?;

    let origin = content
        .loc
        .to_f64()
        .to_physical(scale)
        .to_i32_round::<i32>();
    let elements: Vec<WaylandSurfaceRenderElement<PixmanRenderer>> =
        render_elements_from_surface_tree(
            renderer,
            root,
            (-origin.x, -origin.y),
            scale,
            1.0,
            Kind::Unspecified,
        );

    // Smithay's pixman renderer samples outside a texture as transparent
    // (Repeat::None), so bilinear upscaling leaves a half-transparent edge.
    // Whole-number scales are exact with nearest; fractional ones keep
    // bilinear and that edge (README, known issues).
    let filter = if scale.fract() == 0.0 {
        TextureFilter::Nearest
    } else {
        TextureFilter::Linear
    };
    if let Err(err) = renderer.upscale_filter(filter) {
        log::error!("compose: cannot set the filter: {err}");
    }

    let size: Size<i32, Physical> = (width, height).into();
    let damage = [Rectangle::from_size(size)];
    let mut image = buf.pixman_image(FormatCode::A8R8G8B8, width, height, stride)?;
    let result = (|| {
        let mut target = renderer.bind(&mut image)?;
        let mut frame = renderer.render(&mut target, size, Transform::Normal)?;
        frame.clear(Color32F::TRANSPARENT, &damage)?;
        draw_render_elements(&mut frame, scale, &elements, &damage)?;
        let _sync = frame.finish()?;
        Ok::<(), smithay::backend::renderer::pixman::PixmanError>(())
    })();
    drop::<Image<'static, 'static>>(image);
    if let Err(err) = result {
        log::error!("compose: pixman failed: {err}");
        return None;
    }
    Some(Frame {
        buf,
        width,
        height,
        stride,
        scale: scale as f32,
    })
}

/// FNV-1a over what composing a tree depends on besides its pixels' values:
/// the content box, the scale and, per surface in stacking order, which
/// surface, where, its view and its commit counter (new pixels or damage).
/// Equal signatures compose equal frames, so a commit that changes none
/// of it is not composed again.
pub fn signature(root: &WlSurface, content: Rectangle<i32, Logical>, scale: f64) -> u64 {
    let mut hash = Fnv::default();
    hash.add(format!("{content:?} {scale}").as_bytes());
    with_surface_tree_downward(
        root,
        (),
        |_, _, _| TraversalAction::DoChildren(()),
        |surface, states, _| {
            hash.add(&surface.id().protocol_id().to_le_bytes());
            if let Some(data) = states.data_map.get::<RendererSurfaceStateUserData>() {
                let data = data.lock().unwrap();
                hash.add(format!("{:?} {:?}", data.view(), data.current_commit()).as_bytes());
            }
        },
        |_, _, _| true,
    );
    hash.0
}

struct Fnv(u64);

impl Default for Fnv {
    fn default() -> Self {
        Fnv(0xcbf2_9ce4_8422_2325)
    }
}

impl Fnv {
    fn add(&mut self, bytes: &[u8]) {
        for &b in bytes {
            self.0 ^= u64::from(b);
            self.0 = self.0.wrapping_mul(0x0100_0000_01b3);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn pixel_sizes_round() {
        assert_eq!(pixel_size((100, 50).into(), 1.0), (100, 50));
        assert_eq!(pixel_size((101, 51).into(), 1.25), (126, 64));
        assert_eq!(pixel_size((0, 10).into(), 2.0), (0, 20));
    }

    #[test]
    fn fourcc() {
        assert_eq!(DRM_FORMAT_ARGB8888, 0x3432_5241);
    }
}
