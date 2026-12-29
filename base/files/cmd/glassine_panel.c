// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The panel as UEFI's graphics output, portrait, and the states of a drawing
 * (base/docs/panel.md). A drawing runs beside the loader and ends at the latest
 * in ExitBootServices or a reset. Nothing touches the backend before the first drawing.
 */
#include <command.h>
#include <cpu_func.h>
#include <efi_loader.h>
#include <glassine_panel.h>
#include <malloc.h>
#include <time.h>
#include <u-boot/crc.h>
#include <asm/byteorder.h>
#include <asm/cache.h>
#include <linux/delay.h>
#include <linux/string.h>

#define DRAW_MS		4000	/* a drawing that takes longer never ends */
#define SETTLE_MS	50	/* after the last partial Blt */
#define PIXEL_BLT_ONLY	3	/* UEFI's; U-Boot's header doesn't name it */

static const efi_guid_t gop_guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;

static u8 *ui;			/* the screen as the loader wrote it, grey */
static u8 *native;		/* as the panel scans it */
static bool dirty, busy, inited, refused, shown;
static u32 shown_crc;
static ulong blt_at, draw_at;

/*
 * What the panel shows, for the kernel's display driver: it starts from it instead of
 * clearing the panel. Only a drawing that ended leaves one, and only until the next.
 */
#define PICTURE_AT	CONFIG_GLASSINE_PANEL_PICTURE_AT

static void picture_flush(size_t n)
{
	flush_dcache_range(PICTURE_AT, PICTURE_AT + ALIGN(n, ARCH_DMA_MINALIGN));
}

void glassine_panel_forget(void)
{
	memset((void *)PICTURE_AT, 0, sizeof(struct panel_picture));
	picture_flush(sizeof(struct panel_picture));
}

static void picture_leave(void)
{
	struct panel_picture *p = (void *)PICTURE_AT;

	memcpy(p + 1, native, PANEL_W * PANEL_H);
	p->version = cpu_to_le32(PANEL_PICTURE_VERSION);
	p->width = cpu_to_le32(PANEL_W);
	p->height = cpu_to_le32(PANEL_H);
	p->crc = cpu_to_le32(crc32(crc32(0, (u8 *)&p->version, 12), native, PANEL_W * PANEL_H));
	memcpy(p->magic, PANEL_PICTURE_MAGIC, sizeof(p->magic));
	picture_flush(sizeof(*p) + PANEL_W * PANEL_H);
}

static void end_drawing(bool ok)
{
	const struct panel_ops *b = &glassine_panel_backend;

	busy = false;
	if (ok) {
		b->off();
		b->mark(false);
		picture_leave();
		printf("panel: drawn in %lu ms\n", get_timer(draw_at));
	} else {
		b->abort();
		refused = true;		/* and the mark stays */
		printf("panel: the drawing didn't end: given up\n");
	}
}

static void poll_drawing(void)
{
	if (!busy)
		return;
	if (glassine_panel_backend.done())
		end_drawing(true);
	else if (get_timer(draw_at) >= DRAW_MS)
		end_drawing(false);
}

static void wait_drawing(void)
{
	while (busy) {
		poll_drawing();
		if (busy)
			udelay(1000);
	}
}

static void flush_screen(void)
{
	const struct panel_ops *b = &glassine_panel_backend;
	const char *why;
	u32 crc;

	if (!dirty || refused)
		return;
	wait_drawing();
	dirty = false;
	crc = crc32(0, ui, UI_W * UI_H);
	if (refused || (shown && crc == shown_crc))
		return;
	glassine_panel_forget();
	if (!native)
		native = malloc(PANEL_W * PANEL_H);
	if (!native) {
		why = "no memory";
		goto no;
	}
	panel_rotate(ui, native);
	/* from here on a hang or a power cut is a drawing that didn't finish */
	if (b->mark(true)) {
		why = "the mark can't be written";
		goto no;
	}
	if (!inited) {
		why = b->init();
		if (why) {
			b->mark(false);		/* nothing was driven */
			goto no;
		}
		inited = true;
	}
	draw_at = get_timer(0);
	why = b->start(native);
	if (why)
		goto no;		/* it may have had power: the mark stays */
	busy = true;
	shown = true;
	shown_crc = crc;
	return;
no:
	refused = true;
	printf("panel: nothing is drawn: %s\n", why);
}

void glassine_panel_finish(void)
{
	if (!ui)
		return;
	flush_screen();
	wait_drawing();
	if (inited) {
		glassine_panel_backend.quiesce();
		inited = false;
	}
}

/* ---- the graphics output --------------------------------------------------------- */

static struct efi_gop_mode_info info = {
	.version = 0,
	.width = UI_W,
	.height = UI_H,
	.pixel_format = PIXEL_BLT_ONLY,	/* no frame buffer */
	.pixels_per_scanline = UI_W,
};

static struct efi_gop_mode mode = {
	.max_mode = 1,
	.info = &info,
	.info_size = sizeof(info),
};

static efi_status_t EFIAPI query_mode(struct efi_gop *this, u32 number,
				      efi_uintn_t *size, struct efi_gop_mode_info **out)
{
	efi_status_t ret = EFI_INVALID_PARAMETER;

	EFI_ENTRY("%p, %x, %p, %p", this, number, size, out);
	if (size && out && !number) {
		ret = efi_allocate_pool(EFI_BOOT_SERVICES_DATA, sizeof(info), (void **)out);
		if (ret == EFI_SUCCESS) {
			**out = info;
			*size = sizeof(info);
		}
	}
	return EFI_EXIT(ret);
}

static efi_status_t EFIAPI set_mode(struct efi_gop *this, u32 number)
{
	EFI_ENTRY("%p, %x", this, number);
	return EFI_EXIT(number ? EFI_UNSUPPORTED : EFI_SUCCESS);
}

static bool inside(efi_uintn_t x, efi_uintn_t y, efi_uintn_t w, efi_uintn_t h)
{
	return w <= UI_W && x <= UI_W - w && h <= UI_H && y <= UI_H - h;
}

static efi_status_t EFIAPI blt(struct efi_gop *this, struct efi_gop_pixel *buf, u32 op,
			       efi_uintn_t sx, efi_uintn_t sy, efi_uintn_t dx,
			       efi_uintn_t dy, efi_uintn_t w, efi_uintn_t h,
			       efi_uintn_t delta)
{
	struct efi_gop_pixel *row;
	efi_uintn_t x, y;
	u8 g;

	EFI_ENTRY("%p, %p, %u, %zu, %zu, %zu, %zu, %zu, %zu, %zu", this, buf, op,
		  sx, sy, dx, dy, w, h, delta);
	if (!delta)
		delta = w * sizeof(*buf);
	if (!buf || !w || !h)
		return EFI_EXIT(EFI_INVALID_PARAMETER);
	if (op == EFI_BLT_VIDEO_TO_BLT_BUFFER) {
		if (!inside(sx, sy, w, h))
			return EFI_EXIT(EFI_INVALID_PARAMETER);
		for (y = 0; y < h; y++) {
			row = (void *)((u8 *)buf + (dy + y) * delta);
			for (x = 0; x < w; x++) {
				g = ui[(sy + y) * UI_W + sx + x];
				row[dx + x] = (struct efi_gop_pixel){ g, g, g, 0 };
			}
		}
		return EFI_EXIT(EFI_SUCCESS);
	}
	if ((op != EFI_BLT_BUFFER_TO_VIDEO && op != EFI_BLT_VIDEO_FILL) || !inside(dx, dy, w, h))
		return EFI_EXIT(EFI_INVALID_PARAMETER);
	for (y = 0; y < h; y++) {
		u8 *to = ui + (dy + y) * UI_W + dx;

		if (op == EFI_BLT_VIDEO_FILL) {
			memset(to, panel_grey(buf->red, buf->green, buf->blue), w);
			continue;
		}
		row = (void *)((u8 *)buf + (sy + y) * delta);
		for (x = 0; x < w; x++)
			to[x] = panel_grey(row[sx + x].red, row[sx + x].green,
					   row[sx + x].blue);
	}
	dirty = true;
	blt_at = get_timer(0);
	/* the whole screen is a picture: show it now, beside what the loader does next */
	if (w == UI_W && h == UI_H)
		flush_screen();
	return EFI_EXIT(EFI_SUCCESS);
}

static struct efi_gop gop = {
	.query_mode = query_mode,
	.set_mode = set_mode,
	.blt = blt,
	.mode = &mode,
};

/* a handle with a device path of its own: a display, not the console splitter's */
static struct {
	struct efi_device_path_vendor vendor;
	struct efi_device_path end;
} __packed path = {
	.vendor = {
		.dp = { DEVICE_PATH_TYPE_HARDWARE_DEVICE, DEVICE_PATH_SUB_TYPE_VENDOR,
			sizeof(struct efi_device_path_vendor) },
		.guid = EFI_GUID(0x6c1b3f0a, 0x7d52, 0x4e8b, 0x9a, 0x21,
				 0x67, 0x6c, 0x61, 0x73, 0x73, 0x69),
	},
	.end = { DEVICE_PATH_TYPE_END, DEVICE_PATH_SUB_TYPE_END, sizeof(struct efi_device_path) },
};

static void EFIAPI on_timer(struct efi_event *event, void *context)
{
	EFI_ENTRY("%p, %p", event, context);
	if (busy)
		poll_drawing();
	else if (dirty && get_timer(blt_at) >= SETTLE_MS)
		flush_screen();
	EFI_EXIT(EFI_SUCCESS);
}

static void EFIAPI on_leave(struct efi_event *event, void *context)
{
	EFI_ENTRY("%p, %p", event, context);
	glassine_panel_finish();
	EFI_EXIT(EFI_SUCCESS);
}

static bool screen(void)
{
	if (!ui) {
		ui = malloc(UI_W * UI_H);
		if (ui)
			memset(ui, 0xf0, UI_W * UI_H);
	}
	return ui;
}

void glassine_panel_install(void)
{
	const struct panel_ops *b = &glassine_panel_backend;
	struct efi_event *timer, *exit_boot, *reset;
	efi_handle_t handle = NULL;

	if (b->marked()) {
		b->mark(false);
		printf("panel: the last drawing didn't finish: nothing is drawn at this start\n");
		return;
	}
	if (!screen() || efi_init_obj_list() != EFI_SUCCESS ||
	    /* neither the loader nor the kernel may use the picture's memory */
	    efi_add_memory_map(PICTURE_AT, PANEL_PICTURE_SIZE, EFI_RESERVED_MEMORY_TYPE) != EFI_SUCCESS ||
	    efi_create_event(EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, on_timer, NULL,
			     NULL, &timer) != EFI_SUCCESS ||
	    efi_set_timer(timer, EFI_TIMER_PERIODIC, 20 * 10000) != EFI_SUCCESS ||
	    efi_create_event(EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_CALLBACK, on_leave, NULL,
			     NULL, &exit_boot) != EFI_SUCCESS ||
	    /* a reset or power-off asked for while a drawing runs waits for it */
	    efi_create_event(EVT_NOTIFY_SIGNAL, TPL_CALLBACK, on_leave, NULL,
			     &efi_guid_event_group_reset_system, &reset) != EFI_SUCCESS ||
	    efi_install_multiple_protocol_interfaces(&handle, &efi_guid_device_path, &path,
						     &gop_guid, &gop,
						     NULL) != EFI_SUCCESS)
		printf("panel: no graphics output\n");
}

#if IS_ENABLED(CONFIG_GLASSINE_PANEL_CMD)
/* bring-up from the trial build's console: `check` never switches the high voltage on */
static int do_panel(struct cmd_tbl *cmdtp, int flag, int argc, char *const argv[])
{
	const struct panel_ops *b = &glassine_panel_backend;
	const char *why;
	unsigned int u, v;

	if (argc != 2)
		return CMD_RET_USAGE;
	printf("panel: mark %s\n", b->marked() ? "set" : "clear");
	if (!strcmp(argv[1], "check")) {
		why = b->init();
		printf("panel: check: %s\n", why ? why : "ok");
		if (!why)
			b->quiesce();
		return why ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
	}
	if (strcmp(argv[1], "test") || !screen())
		return CMD_RET_USAGE;
	/* 16 greys from black at the top; a black square top left, a small one top right */
	for (v = 0; v < UI_H; v++)
		for (u = 0; u < UI_W; u++)
			ui[v * UI_W + u] = v < 362 ? 0xf0 : ((v - 362) * 16 / (UI_H - 362)) << 4;
	for (v = 40; v < 240; v++)
		for (u = 40; u < 240; u++)
			ui[v * UI_W + u] = 0;
	for (v = 40; v < 120; v++)
		for (u = UI_W - 120; u < UI_W - 40; u++)
			ui[v * UI_W + u] = 0;
	b->mark(false);
	refused = false;
	shown = false;
	dirty = true;
	glassine_panel_finish();
	return refused ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
}

U_BOOT_CMD(glassine_panel, 2, 0, do_panel, "the e-paper panel: check or test", "check|test");
#endif
