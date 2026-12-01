//! The C interface (`include/koan_*.h`): every `extern "C"` function, and
//! nothing else. Each one checks its pointers and calls the Rust side.
//!
//! Implemented so far: `koan_queue.h` and `koan_frame.h`.

use std::{
    ffi::{c_int, c_void},
    ptr,
};

use crate::{
    frame::{self, Stats},
    queue::{Command, Payload, Queue},
};

// ---------------------------------------------------------------------------
// koan_queue.h
// ---------------------------------------------------------------------------

#[unsafe(no_mangle)]
pub extern "C" fn koan_queue_create() -> *mut Queue {
    match Queue::new() {
        Ok(queue) => Box::into_raw(Box::new(queue)),
        Err(err) => {
            log::error!("koan_queue: cannot create the wake pipe: {err}");
            ptr::null_mut()
        }
    }
}

/// # Safety
/// `queue` is null or from `koan_queue_create()`, destroyed once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_destroy(queue: *mut Queue) {
    if !queue.is_null() {
        // SAFETY: caller's contract.
        drop(unsafe { Box::from_raw(queue) });
    }
}

/// # Safety
/// `queue` is null or live; `payload` is null or a payload of `type_`
/// (see `Queue::push`).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_push(
    queue: *mut Queue,
    type_: c_int,
    payload: *const Payload,
    completion_sem: *mut libc::sem_t,
) -> *mut Command {
    // SAFETY: caller's contract.
    let (Some(queue), Some(payload)) = (unsafe { queue.as_ref() }, unsafe { payload.as_ref() })
    else {
        return ptr::null_mut();
    };
    // SAFETY: caller's contract.
    unsafe { queue.push(type_, payload, completion_sem) }
}

/// # Safety
/// `queue` is null or live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_get_wake_fd(queue: *mut Queue) -> c_int {
    // SAFETY: caller's contract.
    unsafe { queue.as_ref() }.map_or(-1, Queue::wake_fd)
}

/// `int (*processor)(struct koan_command *, void *)`
pub type Processor = unsafe extern "C" fn(cmd: *mut Command, userdata: *mut c_void) -> c_int;

/// # Safety
/// `queue` is null or live; the processor must not free the command or
/// its payload.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_drain_direction(
    queue: *mut Queue,
    direction: c_int,
    processor: Option<Processor>,
    userdata: *mut c_void,
) -> c_int {
    // SAFETY: caller's contract.
    let (Some(queue), Some(processor)) = (unsafe { queue.as_ref() }, processor) else {
        return -1;
    };
    // SAFETY: the processor gets a live command for the duration of the
    // call, as the header promises.
    queue.drain(direction, |cmd| unsafe { processor(cmd, userdata) })
}

/// # Safety
/// `queue` is null or live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_wake(queue: *mut Queue) -> c_int {
    // SAFETY: caller's contract.
    match unsafe { queue.as_ref() }.map(Queue::wake) {
        Some(Ok(())) => 0,
        Some(Err(err)) => {
            log::error!("koan_queue: failed to write the wake pipe: {err}");
            -1
        }
        None => -1,
    }
}

/// # Safety
/// `queue` is null or live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_queue_shutdown(queue: *mut Queue) {
    // SAFETY: caller's contract.
    unsafe { koan_queue_wake(queue) };
}

// ---------------------------------------------------------------------------
// koan_frame.h
// ---------------------------------------------------------------------------

#[unsafe(no_mangle)]
pub extern "C" fn koan_frame_alloc(size: usize) -> *mut c_void {
    frame::alloc(size)
}

/// # Safety
/// `frame` is null or from `koan_frame_alloc()` and not released yet.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_frame_release(frame: *mut c_void) {
    // SAFETY: caller's contract.
    unsafe { frame::release(frame) }
}

#[unsafe(no_mangle)]
pub extern "C" fn koan_frame_trim() {
    frame::trim();
}

/// # Safety
/// `stats` is null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn koan_frame_get_stats(stats: *mut Stats) {
    // SAFETY: caller's contract.
    if let Some(stats) = unsafe { stats.as_mut() } {
        *stats = frame::stats();
    }
}
