// The two clocks an evaluation is measured on: the CPU time of its own thread, and the wall clock.
//
// A deadline on the wall clock refused good scripts on a busy machine (2026-12-24): the thread waited for a CPU, or for
// the disk in a store commit, and that wait was counted as the script's. The thread's CPU time counts only what the
// script and its host calls compute. An evaluation runs whole on one thread, so both readings come from that thread.

use std::os::raw::c_void;
use std::time::Instant;

/// Writes the CPU time of the evaluating thread and the wall clock, both in microseconds from any fixed start.
pub type NexusA13ClockReadFn =
    unsafe extern "C" fn(clock_ctx: *mut c_void, cpu_us: *mut u64, wall_us: *mut u64);

/// A caller's own clock. A null `read` (every caller but a test) is the machine's.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct NexusA13EvalClock {
    pub clock_ctx: *mut c_void,
    pub read: Option<NexusA13ClockReadFn>,
}

#[cfg(test)]
impl NexusA13EvalClock {
    pub const MACHINE: Self = Self { clock_ctx: std::ptr::null_mut(), read: None };
}

pub(crate) struct Stopwatch {
    source: NexusA13EvalClock,
    started: Instant,
    cpu_start_us: u64,
    wall_start_us: u64,
}

// SAFETY: `clock_ctx` is only passed back to its own `read`, on the thread that evaluates.
unsafe impl Send for Stopwatch {}
unsafe impl Sync for Stopwatch {}

impl Stopwatch {
    pub(crate) fn start(source: NexusA13EvalClock) -> Self {
        let (cpu_start_us, wall_start_us) = match source.read {
            Some(read) => read_both(read, source.clock_ctx),
            None => (thread_cpu_us().unwrap_or(0), 0),
        };
        Self { source, started: Instant::now(), cpu_start_us, wall_start_us }
    }

    pub(crate) fn wall_us(&self) -> u64 {
        match self.source.read {
            Some(read) => read_both(read, self.source.clock_ctx).1.saturating_sub(self.wall_start_us),
            None => self.started.elapsed().as_micros() as u64,
        }
    }

    /// A machine that will not say falls back to the wall clock, so a runaway script is still stopped.
    pub(crate) fn cpu_us(&self) -> u64 {
        match self.source.read {
            Some(read) => read_both(read, self.source.clock_ctx).0.saturating_sub(self.cpu_start_us),
            None => match thread_cpu_us() {
                Some(now) => now.saturating_sub(self.cpu_start_us),
                None => self.wall_us(),
            },
        }
    }
}

fn read_both(read: NexusA13ClockReadFn, ctx: *mut c_void) -> (u64, u64) {
    let (mut cpu, mut wall) = (0u64, 0u64);
    unsafe { read(ctx, &mut cpu, &mut wall) };
    (cpu, wall)
}

#[cfg(unix)]
fn thread_cpu_us() -> Option<u64> {
    use std::os::raw::{c_int, c_long};
    // time_t and tv_nsec are both C longs on every Unix this is built for.
    #[repr(C)]
    struct Timespec {
        tv_sec: c_long,
        tv_nsec: c_long,
    }
    extern "C" {
        fn clock_gettime(clock: c_int, out: *mut Timespec) -> c_int;
    }
    // CLOCK_THREAD_CPUTIME_ID, as each system's <time.h> has it.
    #[cfg(any(target_os = "linux", target_os = "android"))]
    const THREAD_CPU: c_int = 3;
    #[cfg(any(target_os = "macos", target_os = "ios"))]
    const THREAD_CPU: c_int = 16;
    #[cfg(target_os = "freebsd")]
    const THREAD_CPU: c_int = 14;
    let mut t = Timespec { tv_sec: 0, tv_nsec: 0 };
    if unsafe { clock_gettime(THREAD_CPU, &mut t) } != 0 {
        return None;
    }
    Some((t.tv_sec as u64) * 1_000_000 + (t.tv_nsec as u64) / 1_000)
}

#[cfg(windows)]
fn thread_cpu_us() -> Option<u64> {
    #[repr(C)]
    #[derive(Clone, Copy, Default)]
    struct FileTime {
        low: u32,
        high: u32,
    }
    #[link(name = "kernel32")]
    extern "system" {
        fn GetCurrentThread() -> *mut c_void;
        fn GetThreadTimes(
            thread: *mut c_void,
            created: *mut FileTime,
            exited: *mut FileTime,
            kernel: *mut FileTime,
            user: *mut FileTime,
        ) -> i32;
    }
    let (mut created, mut exited) = (FileTime::default(), FileTime::default());
    let (mut kernel, mut user) = (FileTime::default(), FileTime::default());
    if unsafe { GetThreadTimes(GetCurrentThread(), &mut created, &mut exited, &mut kernel, &mut user) } == 0 {
        return None;
    }
    // In units of 100 ns, and moved on once a timer tick (about 16 ms).
    let units = |t: FileTime| (u64::from(t.high) << 32) | u64::from(t.low);
    Some((units(kernel) + units(user)) / 10)
}
