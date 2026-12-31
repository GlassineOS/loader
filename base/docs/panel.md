# The start picture: the panel in the base layer

GlassineOS/boot spec 018, stage 4 (FR-004, FR-005, FR-008, FR-011 to FR-013, SC-004).
Device: Tolino Vision 3 HD (i.MX6SL with its EPDC, TPS65185 panel power chip, a 1448x1072
panel mounted with its left edge at the top).

**Status:** the states and what reaches the panel are shown in QEMU with a stand-in
panel; waveform checks, voltage rules, rotation and timing numbers are host-tested. The
EPDC and TPS65185 driver has not run on the device.

## The interface: the graphics output the loader already speaks

The base layer offers UEFI's Graphics Output Protocol on a handle with a device path of
its own, so the loader's `gop` backend draws on it unchanged. It is **not** U-Boot's
video stack: that one clears the screen when it starts and puts the console on it.

- One mode, **portrait 1072x1448**. The base layer turns it to the panel:
  portrait (u, v) is native (x, y) = (v, 1071 − u), as the installed system's
  `rotation=cw`. The splash store's images are made for this mode.
- `PixelBltOnly`, no framebuffer address: the kernel's EFI stub leaves it alone.
- A pixel becomes grey by the splash format's luma, in 16 levels (the upper 4 bits).
- A Blt has no "show" call. A Blt of the whole screen is shown at once (the splash is
  one such Blt); parts are shown 50 ms after the last one. A screen that has not changed
  is not driven again.
- Every drawing is one full update of the whole panel in GC16.

## Power: who switches what, in which order

The base layer alone, and only when something is drawn. A start that draws nothing (a
resume, see below) touches neither the panel, the controller nor the power chip.

Set-up, once, at the first drawing:

1. Mark "drawing" (below).
2. Power the display domain up (GPC); if the maker's bootloader left the EPDC running a
   drawing, wait for it (2 s at most).
3. Read the waveform from the eMMC and check it.
4. The power chip's supply on, 20 ms. PWRUP and VCOM_CTRL low. Wait for power good to
   drop.
5. WAKEUP low 100 ms, high 50 ms: the chip reloads the VCOM its maker stored in it.
   Read it, add the board's offset (a device tree property, as the Linux driver's),
   check it, write it to the volatile registers and read it back. VPOS/VNEG stay at
   15 V (VADJ 3, the chip's own default).
6. EPDC clocks: pixel 80 MHz and AXI 160 MHz, both from the running USB PLL (480 MHz).

Each drawing:

1. Temperature from the power chip.
2. V3P3 switch on, 2 ms; EPDC pads to their function; EPDC reset and set up.
3. PWRUP high, wait for power good (200 ms at most), 5 ms, VCOM_EN, VCOM_CTRL high.
4. Submit the update. The EPDC draws from memory by itself.
5. When it is done: VCOM_CTRL low, PWRUP low, pads back to pulled-down inputs, wait for
   power good to drop.

The V3P3 switch stays on until the kernel's driver sends the chip to sleep (the rails
need seconds to discharge; Linux waits 4 s before it switches V3P3 off).

## The waveform and VCOM (FR-011)

Both come from the unit at each start; no image or repository has either.

- **Waveform:** eMMC user area, byte 0x700000, behind a 16-byte header with a magic and
  the size, in the EPDC's own layout (what the installed system loads as `epdc.fw`).
  Checked: magic, size 100 KiB to 12 MiB, the mode and temperature counts, rising
  temperature bounds, 5-bit pixel states, and that the GC16 table and every one of its
  temperature entries lie inside the file. The file has no checksum that can be checked
  in this layout. A 4-bit waveform is refused.
- **VCOM:** the TPS65185's stored value. Refused: the chip's unprogrammed default, a
  result outside 0.5 to 4.0 V, a read or write-back that fails.
- **The chip's memory is never programmed:** every register write goes through one
  function that allows only ENABLE (V3P3, VCOM_EN), VADJ, VCOM1, VCOM2 (voltage bit 8
  only: PROG, ACQ and HiZ always zero) and the temperature start bit.

Any refusal: nothing is drawn, and the start goes on.

## What is on screen before

The maker's bootloader leaves its picture, and the panel keeps it. The controller's
working buffer is ours and starts as "all white", so GC16 drives every pixel as if from
white. GC16 takes every pixel through black and white, so a faint ghost of the maker's
picture is the worst expected. There is no clearing (INIT) flash: it would cost about two
seconds and break 011 FR-018. To be looked at on the device.

## A resume (FR-012)

A resume shows the picture the running system left for it: `glassine-hibernate` writes
the session's picture with the shell's resume notice as the splash store's one-time
override (011 FR-024 to FR-028a), as on every device. The loader draws it once and
removes it; the kernel that loads the session takes it over like a start picture (below).
With `HIBERNATE_PICTURE=no` there is none, and the start picture is drawn.

The splash store's **leave-the-screen override** (011 FR-014) still means that nothing is
drawn: the loader removes it, and the base layer never touches the panel. The restart
screen uses it.

## After a drawing that didn't finish (FR-013)

A reset or power-off the loader asks for waits for a running drawing (UEFI's reset
event group), so only a hang, a crash or a power cut leaves the mark.

The mark is **bit 30 of SNVS_LPGPR**, a battery-backed register that survives a reset.
The maker's bootloader reads and clears only bits 7 and 8 of it, each by itself.

- Set, and read back, before the first touch of the panel's hardware; cleared when the
  drawing is done and the power is off. If it doesn't read back, nothing is drawn.
- Found set at a start: cleared, and this start has no graphics output. The next start
  draws again.
- A drawing that hangs the processor is ended by the watchdog, so every second start at
  worst is one with a drawing: never a loop.
- A refusal after the drawing was begun (no temperature, no power good) leaves the mark
  too: the next start doesn't touch the panel.
- No flash write, ever, and no change of the boot partition's format.
- Limit: if the register loses power (the battery out, or a power-off that cuts its
  domain), the mark is gone and the next start tries to draw.

## Hand-over to the kernel

The loader reads and checks the kernel while the panel draws. The base layer finishes
in a UEFI timer, and at the latest in `ExitBootServices`, where it **waits** for the
drawing and switches off. A kernel can't start during a drawing: it would reuse the
memory the EPDC reads, gate its clocks, and leave the panel powered. The wait is bounded
(4 s); past it the EPDC is reset, the power switched off and the mark left set.

The Linux driver finds:

- **EPDC:** out of reset, idle, interrupts masked and cleared, its clocks gated. The
  driver resets it and sets every register and clock itself.
- **TPS65185:** rails off, power good low, V3P3 on, awake. Its probe lowers PWRUP, sends
  the chip to sleep and wakes it, then takes VCOM from the chip and adds the offset
  once, as it does today.
- **Pins and power domain:** pads as pulled-down inputs, the display domain on.

### The picture for the kernel

When a drawing has ended, the base layer leaves what the panel shows in 1.5 MiB of memory
reserved in both device trees (0x98000000, `no-map`): a 64-byte header (`EPDCPICT`,
version, size, CRC-32), then a grey byte a pixel as the panel scans them. The Linux
driver takes it once: it starts from that picture instead of clearing the panel, so the
start picture stays until the desktop's first frame, and only what differs is driven.

- Every start removes the header before anything else, and so does every new drawing: RAM
  can outlast a reset, and a picture that isn't shown must not be believed.
- No header, a wrong size or a wrong checksum: the driver clears the panel, as before.
- After a hibernation the loader has drawn over the hibernated screen, so the header is
  there, and the driver draws the session's own screen again.

## Time (SC-004: at most 2 s longer than today)

Estimates, to be measured: set-up 150 ms for the chip's sleep and wake, 20 ms supply,
tens of ms for the waveform and the picture, power-up about 50 ms. The drawing itself
(about 0.5 to 1 s) runs beside the loader's reading and checking of the kernel (0.7 s on
the device) and the kernel's own unpacking before `ExitBootServices`. A start with
nothing to draw costs nothing. A panel that never answers costs 4 s once, and the next
start draws nothing.

## Trial commands

The trial build has `glassine_panel check` (everything up to but without the panel's
high voltage: waveform, power chip, VCOM plausibility, temperature; prints no value of
the unit) and `glassine_panel test` (draws a test pattern). The installed build has
neither.
