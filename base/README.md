# The base layer

A small U-Boot for devices whose own bootloader can't start a UEFI program
(GlassineOS/boot, spec 018). The maker's bootloader starts it from memory, it gives the
GlassineOS loader UEFI, and nothing else: no network, no stored settings, no voltages.

- `u-boot.version`: the official release it is built from.
- `patches/`: our changes to it. `files/`: the board, copied over the source.

Trial build: storage writes are compiled out, output is also kept in on-chip memory for the
next system to read, and the watchdog restarts the device 60 s after the first instruction.
When nothing can be started it waits on USB for `fastboot oem console` and
`fastboot oem run:`.

Shown on a Tolino Vision 3 HD on 2026-12-29, from memory: it starts behind the maker's
bootloader, reads the internal storage's partition table, and starts a kernel with
`CONFIG_EFI_STUB` through UEFI into the installed system, also picked and checked by the
GlassineOS loader. **Not shown:** the
start from the storage, the time against a direct start.
