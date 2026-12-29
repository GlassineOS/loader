# The base layer

A small U-Boot for devices whose own bootloader can't start a UEFI program
(GlassineOS/boot, spec 018). The maker's bootloader starts it from memory, it gives the
GlassineOS loader UEFI, and nothing else: no network, no stored settings, no voltages.

- `u-boot.version`: the official release it is built from.
- `patches/`: our changes to it. `files/`: the board, copied over the source.

Trial build: storage writes are compiled out, and when nothing can be started it waits on
USB for `fastboot oem console` and `fastboot oem run:`. **Not started on a device yet.**
