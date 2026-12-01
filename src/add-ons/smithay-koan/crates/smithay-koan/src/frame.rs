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
