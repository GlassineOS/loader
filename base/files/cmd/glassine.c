// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Starts the GlassineOS loader that came with this image as its ramdisk, and shows it
 * the FAT area of the boot partition the image names (GlassineOS/boot
 * docs/boot-partition.md, "A FAT area behind a base layer").
 */
#include <blk.h>
#include <blkmap.h>
#include <command.h>
#include <cpu_func.h>
#include <dm.h>
#include <efi_loader.h>
#include <glassine_panel.h>
#include <linux/sizes.h>
#include <part.h>
#include <u-boot/crc.h>
#include <vsprintf.h>
#include <asm/unaligned.h>

#define HEAD		4096
#define TEXT		2048
#define LOADER_MAX	(SZ_1M * 3 - HEAD)

/* The only blocks of any disk that may be written; nothing until they are known. */
static struct udevice *area_dev;
static lbaint_t area_start, area_blocks;

bool blk_write_allowed(struct udevice *dev, lbaint_t start, lbaint_t count)
{
	if (device_get_uclass_id(dev_get_parent(dev)) == UCLASS_BLKMAP)
		return true;	/* it ends here again, on the disk behind it */
	if (dev == area_dev && start >= area_start && count <= area_blocks &&
	    start - area_start <= area_blocks - count)
		return true;
	printf("write refused: block " LBAFU ", " LBAFU " blocks\n", start, count);
	return false;
}

/* KEY=<decimal> in the header's text */
static bool key(const char *text, const char *name, u64 *val)
{
	size_t n = strlen(name);
	const char *p = text;
	char *end;

	while (*p) {
		if (!strncmp(p, name, n) && p[n] == '=') {
			*val = simple_strtoull(p + n + 1, &end, 10);
			return end != p + n + 1 && (*end == '\n' || !*end);
		}
		p = strchr(p, '\n');
		if (!p)
			return false;
		p++;
	}
	return false;
}

static int start(void)
{
	u8 *h = (u8 *)CONFIG_GLASSINE_LOADER_ADDR;
	const char *text = (const char *)h + TEXT;
	struct udevice *map;
	struct disk_partition part;
	struct blk_desc *disk;
	u64 size, number, offset;
	char devnr[8];

#if IS_ENABLED(CONFIG_GLASSINE_PANEL)
	/* RAM can outlast a reset, and the panel has shown something else since */
	glassine_panel_forget();
#endif
	if (memcmp(h, "GLLOADER", 8) || get_unaligned_le32(h + 8) != 1 ||
	    crc32(0, h, 28) != get_unaligned_le32(h + 28)) {
		puts("no loader in this image\n");
		return -EINVAL;
	}
	size = get_unaligned_le64(h + 16);
	if (!size || size > LOADER_MAX || crc32(0, h + HEAD, size) != get_unaligned_le32(h + 24)) {
		puts("the loader is damaged\n");
		return -EINVAL;
	}
	h[HEAD - 1] = 0;
	if (!key(text, "boot_part", &number) || !key(text, "boot_offset", &offset) ||
	    !number || number > 128 || offset < SZ_1M || offset % HEAD) {
		puts("the image names no boot partition\n");
		return -EINVAL;
	}

	disk = blk_get_dev(CONFIG_GLASSINE_DISK, 0);
	if (!disk || disk->blksz != 512 || part_get_info(disk, number, &part)) {
		printf("partition %llu not found\n", number);
		return -ENODEV;
	}
	offset /= 512;
	if (offset >= part.size) {
		printf("partition %llu is too small\n", number);
		return -ENOSPC;
	}

	area_dev = disk->bdev;
	area_start = part.start + offset;
	area_blocks = part.size - offset;
	if (blkmap_create("glassine-boot", &map) ||
	    blkmap_map_linear(map, 0, area_blocks, area_dev, area_start)) {
		puts("cannot show the boot area\n");
		return -ENOMEM;
	}
	disk = dev_get_uclass_plat(((struct blkmap *)dev_get_plat(map))->blk);
	part_init(disk);
	printf("boot area: partition %llu, block " LBAFU ", " LBAFU " blocks\n", number, area_start, area_blocks);

	snprintf(devnr, sizeof(devnr), "%d", disk->devnum);
	efi_set_bootdev("blkmap", devnr, "/loader.efi", h + HEAD, size);
#if IS_ENABLED(CONFIG_GLASSINE_PANEL)
#if IS_ENABLED(CONFIG_GLASSINE_PANEL_SIM)
	if (key(text, "panel_sim", &offset))
		glassine_panel_sim = offset;
#endif
	glassine_panel_install();
#endif
	efi_binary_run(h + HEAD, size, EFI_FDT_USE_INTERNAL, NULL, 0);
#if IS_ENABLED(CONFIG_GLASSINE_PANEL)
	glassine_panel_finish();
#endif
	puts("the loader came back\n");
	return -EIO;
}

__weak void glassine_nothing_started(void)
{
}

static int do_glassine(struct cmd_tbl *cmdtp, int flag, int argc, char *const argv[])
{
	start();
	glassine_nothing_started();
	return CMD_RET_FAILURE;
}

U_BOOT_CMD(glassine, 1, 0, do_glassine, "start the GlassineOS loader of this image", "");
