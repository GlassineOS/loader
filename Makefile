# Everything runs in Docker; the host needs only docker, make and git.
#   make                 the loader and the test kernel for ARCH (x86_64, aarch64 or armv7)
#   make check           host tests of the core and of tools/gspl-encode
#   make test            QEMU cases for ARCH (CASES=... to pick)
#   make test-fw2        the x86_64 QEMU cases again with Alpine's OVMF (another EDK2 release)
#   make base            the base layer (base/README.md): BASE="trial installed emulator plain"
#   make test-base       the panel's host tests, the base layer in QEMU with the armv7 loader
#   make notices         out/release/NOTICES-ARCH.txt: what the loader has compiled in
#   make gspl-encode-static  gspl-encode for ARCH-unknown-linux-musl (static), and its notices
IMG      := glassine-loader:build
KIMG     := glassine-loader:kernel
AIMG     := glassine-loader:armv7
BIMG     := glassine-loader:base
BASE     ?= trial installed emulator plain
ARCH     ?= x86_64
TARGET   := $(ARCH)-unknown-uefi
KVM      := $(shell [ -w /dev/kvm ] && echo --device /dev/kvm --group-add $$(stat -c %g /dev/kvm))
RUN      := docker run --rm $(KVM) -e QTEST_FW_CODE -e QTEST_FW_VARS -e QTEST_BLESS --user $(shell id -u):$(shell id -g) -v $(CURDIR):/work -w /work $(IMG)
EFI      := target/$(TARGET)/release/glassine-loader.efi
PKGS     := -p glassine-loader -p glassine-test-kernel -p glassine-test-parent
# 32-bit ARM has no UEFI target: an ELF of the bare-metal target, with core built from
# source (RUSTC_BOOTSTRAP lets the pinned stable compiler do that), converted to
# target/armv7-unknown-uefi/. UBOOT is the firmware of its QEMU cases (not in the repository).
# No stand-in parent there: the hand-back cases are a 64-bit firmware's.
ELF      := thumbv7a-none-eabi
UBOOT    ?= out/base/plain/u-boot.bin

.PHONY: all image loader base base-source check-panel test-base gspl-encode-static check mkboot payload test test-fw2 notices clean distclean
all: loader

image: .tmp/image.stamp
.tmp/image.stamp: docker/Dockerfile docker/Dockerfile.kernel
	mkdir -p .tmp
	docker build -q -t $(IMG) -f docker/Dockerfile docker
	docker build -q -t $(KIMG) -f docker/Dockerfile.kernel docker
	touch $@

.tmp/image-armv7.stamp: docker/Dockerfile.armv7 .tmp/image.stamp
	docker build -q -t $(AIMG) -f docker/Dockerfile.armv7 docker
	touch $@

.tmp/image-base.stamp: docker/Dockerfile.base
	mkdir -p .tmp
	docker build -q -t $(BIMG) -f docker/Dockerfile.base docker
	touch $@

out/base/plain/u-boot.bin: | .tmp/image-base.stamp
	$(MAKE) base BASE=plain

base: .tmp/image-base.stamp
	$(subst $(IMG),$(BIMG),$(RUN)) scripts/build-base.sh $(BASE)

base-source: .tmp/image-base.stamp
	$(subst $(IMG),$(BIMG),$(RUN)) scripts/build-base.sh source

check-panel: .tmp/image-base.stamp
	$(subst $(IMG),$(BIMG),$(RUN)) sh -c 'mkdir -p out/test && cc -Wall -Werror -I base/files/include -o out/test/panel_test base/test/panel_test.c base/files/cmd/glassine_panel_logic.c && out/test/panel_test'

test-base: check-panel
	$(MAKE) loader ARCH=armv7
	$(MAKE) base BASE=emulator
	rm -rf out/test/base
	$(subst $(IMG),$(BIMG),$(RUN)) python3 -I base/test/run.py out/base/emulator/u-boot.bin target/armv7-unknown-uefi/release/glassine-loader.efi target/armv7-unknown-uefi/release/glassine-test-kernel.efi out/test/base

third_party/lvgl-9.6.0/.ok: scripts/fetch-lvgl.sh | image
	$(RUN) scripts/fetch-lvgl.sh

loader: image third_party/lvgl-9.6.0/.ok $(if $(filter armv7,$(ARCH)),.tmp/image-armv7.stamp)
ifeq ($(ARCH),armv7)
	$(subst $(IMG),$(AIMG),$(RUN)) env RUSTC_BOOTSTRAP=1 cargo build --release --locked --target $(ELF) -Zbuild-std=core,alloc -Zbuild-std-features=compiler-builtins-mem -p glassine-loader -p glassine-test-kernel
	$(RUN) sh -c 'mkdir -p target/$(TARGET)/release && for p in glassine-loader glassine-test-kernel; do python3 -I tools/elf2efi.py target/$(ELF)/release/$$p target/$(TARGET)/release/$$p.efi || exit 1; done'
else
	$(RUN) cargo build --release --locked --target $(TARGET) $(PKGS)
endif
	$(RUN) cargo build --release --locked -p gspl-encode
	@ls -l $(EFI) | awk '{print "loader ($(ARCH)):", $$5, "bytes"}'
	@sha256sum $(EFI)

check: image
	$(RUN) cargo test --locked -p glassine-loader-core -p gspl-encode

mkboot: image
	$(RUN) sh -c 'cd tests/mkboot && cargo build --release --locked'

payload: out/payload/vmlinuz
out/payload/vmlinuz: image scripts/kernel-payload.sh initramfs/init
	mkdir -p out/payload
	docker run --rm -v $(CURDIR):/src:ro -v $(CURDIR)/out/payload:/o $(KIMG) \
	    sh -c '/src/scripts/kernel-payload.sh /o && chown -R $(shell id -u):$(shell id -g) /o'

test: loader mkboot $(if $(filter x86_64,$(ARCH)),payload)$(if $(filter armv7,$(ARCH)),$(UBOOT))
ifeq ($(ARCH),armv7)
	mkdir -p .tmp && { [ "$(UBOOT)" -ef .tmp/u-boot.bin ] || cp "$(UBOOT)" .tmp/u-boot.bin; }
endif
	$(RUN) python3 -I tests/qemu/run.py --arch $(ARCH) $(CASES)

# Another firmware build than the build image's: Alpine's ovmf (scripts/fetch-alpine-ovmf.sh,
# never committed), for x86_64. The hand-back cases run too: their stand-in parent passes
# the boot partition's device path with the buffer, which this EDK2 release needs.
test-fw2: loader mkboot payload
	scripts/fetch-alpine-ovmf.sh .tmp/fw2
	QTEST_FW_CODE=/work/.tmp/fw2/OVMF_CODE.fd QTEST_FW_VARS=/work/.tmp/fw2/OVMF_VARS.fd \
	    $(RUN) python3 -I tests/qemu/run.py --arch x86_64 $(CASES)

notices: loader
	$(RUN) scripts/notices.sh $(ARCH)

gspl-encode-static: image
	$(RUN) cargo build --release --locked -p gspl-encode --target $(ARCH)-unknown-linux-musl
	$(RUN) scripts/notices.sh --tool $(ARCH)
	@sha256sum target/$(ARCH)-unknown-linux-musl/release/gspl-encode

clean:
	rm -rf target tests/mkboot/target out .tmp

distclean: clean
	rm -rf .cache third_party/lvgl-9.6.0 third_party/*.tar.gz
	-docker rmi $(AIMG) $(IMG) $(KIMG)
