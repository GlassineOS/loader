# The base layer

A small U-Boot for devices whose own bootloader can't start a UEFI program
(GlassineOS/boot, spec 018). The maker's bootloader starts it from memory, it gives the
GlassineOS loader UEFI, and the start picture on the e-paper panel ([docs/panel.md](docs/panel.md)).
Nothing else: no network, no stored settings. The only voltages it sets are the panel's,
when it draws.

- `u-boot.version`: the official release it is built from, and its commit.
- `patches/`: our changes to it. `files/`: the board, copied over the source.
- `make base` builds all variants below into `out/base/<build>/` (`scripts/build-base.sh`), the
  same byte for byte each time; `make test-base` runs the emulator's.

Trial build: storage writes are compiled out, output is also kept in on-chip memory for the
next system to read, and the watchdog restarts the device 60 s after the first instruction.
When nothing can be started it waits on USB for `fastboot oem console` and
`fastboot oem run:`. Its `glassine_panel check` and `glassine_panel test` try the panel by hand.

Shown on a Tolino Vision 3 HD on 2026-12-29, from memory: it starts behind the maker's
bootloader, reads the internal storage's partition table, and starts a kernel with
`CONFIG_EFI_STUB` through UEFI into the installed system, also picked and checked by the
GlassineOS loader. **Not shown:** the
start from the storage, the time against a direct start.

## Starting the loader

The image's ramdisk is the loader behind a header (`tools/pack-loader.py`), with the number of
the boot partition it serves and where the FAT area starts in it. The command `glassine`
(`files/cmd/glassine.c`) checks the header and the loader, shows the area as a disk of its own
and starts the loader. The format is GlassineOS/boot's `docs/boot-partition.md`, "A FAT area
behind a base layer".

- **Writes:** `blk_write` and `blk_erase` refuse every block outside that area, on every disk.
- **When nothing starts:** the installed build asks for the maker's bootloader mode and restarts;
  the trial build waits on USB.

| Build | Configuration | For |
|---|---|---|
| trial | `ntx_imx6sl_defconfig` | starts from memory: USB, a log in on-chip memory, the Home light |
| installed | the same and `ntx_release.config` | no USB, no prompt, no log |
| emulator | `qemu_arm_defconfig` and `glassine_qemu.config` | `test/run.py` |
| plain | `qemu_arm_defconfig` of the untouched release | `make test ARCH=armv7` |

`test/run.py U-BOOT LOADER KERNEL WORKDIR` runs the emulator's build: a start from each boot
partition, damaged images, a missing partition, and writes at both edges of the area; and, with
a stand-in for the panel, what reaches it, a resume, and drawings that never end. It proves
the command, the write limit and when something is drawn, not the reader's own storage driver,
restart or panel. `test/panel_test.c` tests the panel's logic on the host (`make check-panel`).
