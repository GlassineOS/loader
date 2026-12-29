// SPDX-License-Identifier: GPL-2.0-or-later
//! 32-bit ARM (ARMv7-A): milliseconds from the processor's cycle counter (PMCCNTR),
//! calibrated once against the firmware's Stall(), since a Cortex-A9 has no generic
//! timer. Log lines go through the firmware's serial I/O protocol, or its console where
//! it has none (U-Boot), which the base layer keeps on the serial line.
use core::arch::asm;
use core::sync::atomic::{AtomicU32, AtomicU64, Ordering};
use core::time::Duration;
use uefi::boot::{self, SearchType};
use uefi::proto::console::serial::Serial;
use uefi::{CStr16, Identify};

pub const NAME: &str = "armv7";

/// Counter ticks since `init_clock`, and the counter's value at the last look.
static TICKS: AtomicU64 = AtomicU64::new(0);
static LAST: AtomicU32 = AtomicU32::new(0);
static PER_MS: AtomicU64 = AtomicU64::new(0);

fn pmccntr() -> u32 {
    let v: u32;
    unsafe { asm!("isb", "mrc p15, 0, {}, c9, c13, 0", out(reg) v, options(nomem, nostack)) };
    v
}

/// The counter is 32 bits and counts every 64th cycle: at 1 GHz it wraps after 4.5
/// minutes, so it must be read at least that often. Every wait of the loader reads it.
/// One processor and no interrupts of the loader's own, so no update is lost.
fn ticks() -> u64 {
    let now = pmccntr();
    let step = now.wrapping_sub(LAST.load(Ordering::Relaxed));
    let total = TICKS.load(Ordering::Relaxed) + u64::from(step);
    LAST.store(now, Ordering::Relaxed);
    TICKS.store(total, Ordering::Relaxed);
    total
}

pub fn init_clock() {
    unsafe {
        let mut pmcr: u32;
        asm!("mrc p15, 0, {}, c9, c12, 0", out(reg) pmcr, options(nomem, nostack));
        // E: counters on. D: every 64th cycle. DP off: count in secure state too.
        pmcr = (pmcr | 1 | 1 << 3) & !(1 << 5);
        asm!("mcr p15, 0, {}, c9, c12, 0", in(reg) pmcr, options(nomem, nostack));
        // PMCNTENSET: the cycle counter.
        asm!("mcr p15, 0, {}, c9, c12, 1", in(reg) 1u32 << 31, options(nomem, nostack));
    }
    LAST.store(pmccntr(), Ordering::Relaxed);
    let a = ticks();
    boot::stall(Duration::from_millis(20));
    let b = ticks();
    PER_MS.store(((b - a) / 20).max(1), Ordering::Relaxed);
    TICKS.store(0, Ordering::Relaxed);
}

pub fn now_ms() -> u64 {
    let per = PER_MS.load(Ordering::Relaxed);
    if per == 0 {
        return 0;
    }
    ticks() / per
}

pub fn serial_write(bytes: &[u8]) {
    if boot::locate_handle_buffer(SearchType::ByProtocol(&Serial::GUID)).is_ok() {
        crate::log::firmware_serial_write(bytes);
        return;
    }
    // The console takes UCS-2 with a NUL: in pieces, anything but ASCII as '?'.
    for piece in bytes.chunks(64) {
        let mut wide = [0u16; 65];
        for (w, &b) in wide.iter_mut().zip(piece) {
            *w = if b.is_ascii() && b != 0 { u16::from(b) } else { u16::from(b'?') };
        }
        if let Ok(s) = CStr16::from_u16_with_nul(&wide[..=piece.len()]) {
            uefi::system::with_stdout(|o| {
                let _ = o.output_string(s);
            });
        }
    }
}

pub fn halt() -> ! {
    loop {
        unsafe { asm!("wfi") };
    }
}
