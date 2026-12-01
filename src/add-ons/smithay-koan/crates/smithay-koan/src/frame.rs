//! Memory for composed window frames, recycled between frames
//! (`include/koan_frame.h`).
//!
//! A full-screen frame at 5K is about 100 MB. Allocating and freeing one
//! per frame maps and unmaps that much memory each time, and the page
//! faults and TLB shootdowns cost more than composing (wlroots-koan
//! measured it in QEMU at 6384x4076, 200%). Released buffers are kept and
//! handed out again for a frame of the same size.
//!
//! Each buffer starts with a 64-byte header holding its size, so a release
//! needs only the pointer. Thread-safe: frames are allocated on the Wayland
//! thread and released on app_server's.

use std::{ffi::c_void, ptr, sync::Mutex};

use smithay::reexports::pixman;

/// Header size, and the alignment of what callers get.
const HEADER: usize = 64;
/// Released buffers kept at most: a few windows' worth.
const MAX_CACHED: usize = 8;

/// `struct koan_frame_stats`
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    /// Buffers newly allocated.
    pub allocated: u64,
    /// Buffers handed out again.
    pub reused: u64,
    /// Bytes kept for reuse now.
    pub cached_bytes: usize,
    /// Buffers kept for reuse now.
    pub cached: i32,
}

struct Pool {
    /// (size, base address), oldest first.
    cached: Vec<(usize, usize)>,
    allocated: u64,
    reused: u64,
}

static POOL: Mutex<Pool> = Mutex::new(Pool {
    cached: Vec::new(),
    allocated: 0,
    reused: 0,
});

/// A buffer of at least `size` bytes, aligned to 64; null on failure or
/// for size 0. The memory is not cleared.
pub fn alloc(size: usize) -> *mut c_void {
    if size == 0 {
        return ptr::null_mut();
    }
    {
        let mut pool = POOL.lock().unwrap();
        if let Some(i) = pool.cached.iter().position(|&(s, _)| s == size) {
            let (_, base) = pool.cached.remove(i);
            pool.reused += 1;
            return (base + HEADER) as *mut c_void;
        }
    }
    let Some(total) = size.checked_add(HEADER) else {
        return ptr::null_mut();
    };
    let mut base: *mut c_void = ptr::null_mut();
    // SAFETY: base receives the allocation; 64 is a power of two and a
    // multiple of the pointer size.
    if unsafe { libc::posix_memalign(&mut base, HEADER, total) } != 0 {
        return ptr::null_mut();
    }
    POOL.lock().unwrap().allocated += 1;
    // SAFETY: the header is the first HEADER bytes of the allocation, and
    // the buffer starts right after it.
    unsafe {
        base.cast::<usize>().write(size);
        base.cast::<u8>().add(HEADER).cast()
    }
}

/// Give a buffer back; null is ignored.
///
/// # Safety
/// `frame` is null or from [`alloc`] and not released yet.
pub unsafe fn release(frame: *mut c_void) {
    if frame.is_null() {
        return;
    }
    // SAFETY: caller's contract: the header precedes the buffer.
    let (base, size) = unsafe {
        let base = frame.cast::<u8>().sub(HEADER);
        (base, base.cast::<usize>().read())
    };
    let evicted = {
        let mut pool = POOL.lock().unwrap();
        pool.cached.push((size, base as usize));
        (pool.cached.len() > MAX_CACHED).then(|| pool.cached.remove(0).1)
    };
    if let Some(old) = evicted {
        // SAFETY: a kept buffer, out of the pool now, freed once.
        unsafe { libc::free(old as *mut c_void) };
    }
}

/// Free every kept buffer.
pub fn trim() {
    let cached = std::mem::take(&mut POOL.lock().unwrap().cached);
    for (_, base) in cached {
        // SAFETY: kept buffers are ours; each was taken out once.
        unsafe { libc::free(base as *mut c_void) };
    }
}

pub fn stats() -> Stats {
    let pool = POOL.lock().unwrap();
    Stats {
        allocated: pool.allocated,
        reused: pool.reused,
        cached_bytes: pool.cached.iter().map(|&(s, _)| s).sum(),
        cached: pool.cached.len() as i32,
    }
}

/// A frame buffer owned on the Rust side: released when dropped, unless
/// handed to app_server with [`FrameBuf::into_raw`].
pub struct FrameBuf {
    ptr: *mut c_void,
    size: usize,
}

impl FrameBuf {
    pub fn alloc(size: usize) -> Option<FrameBuf> {
        let ptr = alloc(size);
        (!ptr.is_null()).then_some(FrameBuf { ptr, size })
    }

    /// Give up ownership: the receiver releases it with
    /// `koan_frame_release()`.
    pub fn into_raw(self) -> *mut c_void {
        let ptr = self.ptr;
        std::mem::forget(self);
        ptr
    }

    pub fn bytes(&self) -> &[u8] {
        // SAFETY: an allocation of `size` bytes we own; pixman wrote it or
        // it is uninitialised memory read only by tests after a compose
        // filled it.
        unsafe { std::slice::from_raw_parts(self.ptr.cast(), self.size) }
    }

    /// A pixman image over the buffer, for the renderer to draw into. It
    /// must be dropped before the buffer is (`compose` does).
    pub fn pixman_image(
        &mut self,
        format: pixman::FormatCode,
        width: i32,
        height: i32,
        stride: i32,
    ) -> Option<pixman::Image<'static, 'static>> {
        let (w, h, s) = (
            usize::try_from(width).ok()?,
            usize::try_from(height).ok()?,
            usize::try_from(stride).ok()?,
        );
        if s.checked_mul(h)? > self.size || w.checked_mul(4)? > s {
            return None;
        }
        // SAFETY: the buffer holds stride * height bytes, is 64-byte
        // aligned and outlives the image (see above).
        unsafe { pixman::Image::from_raw_mut(format, w, h, self.ptr.cast(), s, false) }.ok()
    }
}

impl Drop for FrameBuf {
    fn drop(&mut self) {
        // SAFETY: still ours (into_raw forgets self).
        unsafe { release(self.ptr) };
    }
}

// SAFETY: plain memory owned by this value alone.
unsafe impl Send for FrameBuf {}

#[cfg(test)]
mod tests {
    use super::*;

    // The pool is process-wide and other tests release frames into it in
    // parallel: only sizes no other test uses are checked exactly.
    #[test]
    fn released_buffers_are_reused_by_size() {
        let before = stats();
        // An odd size no other test uses.
        let a = alloc(4099);
        assert!(!a.is_null());
        assert_eq!(a as usize % HEADER, 0);
        unsafe { a.cast::<u8>().write_bytes(0xab, 4099) };
        unsafe { release(a) };

        let b = alloc(4099);
        assert_eq!(a, b, "same size: the kept buffer comes back");
        let c = alloc(4100);
        assert_ne!(c, b, "other size: a new buffer");
        let after = stats();
        assert!(after.reused > before.reused);
        assert!(after.allocated >= before.allocated + 2);

        unsafe {
            release(b);
            release(c);
            release(ptr::null_mut());
        }
        for _ in 0..MAX_CACHED + 4 {
            let f = alloc(5000);
            unsafe { release(f) };
            let g = alloc(5001);
            let h = alloc(5002);
            unsafe {
                release(g);
                release(h);
            }
        }
        assert!(stats().cached as usize <= MAX_CACHED);
        assert!(alloc(0).is_null());
    }
}
