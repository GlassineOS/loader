/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The start picture on the e-paper panel (base/docs/panel.md): the pure logic
 * (host-tested, glassine_panel_logic.c), the panel behind the graphics output
 * (glassine_panel.c) and its two backends, the i.MX6SL EPDC with a TPS65185 and a
 * stand-in for the emulator.
 */
#ifndef _GLASSINE_PANEL_H
#define _GLASSINE_PANEL_H

#ifdef __UBOOT__
#include <linux/types.h>
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#endif

/* the panel as it scans (mounted with its left edge at the top) */
#define PANEL_W		1448
#define PANEL_H		1072
/* the screen the loader sees: portrait */
#define UI_W		PANEL_H
#define UI_H		PANEL_W

/* geometry */
uint8_t panel_grey(uint8_t r, uint8_t g, uint8_t b);
void panel_rotate(const uint8_t *ui, uint8_t *native);

/* the waveform: the 16 bytes before it in the eMMC, then the file */
#define WF_AT		0x700000
#define WF_MIN		(100 * 1024)
#define WF_MAX		0xc00000
#define WF_GC16		2

struct wf_info {
	const uint8_t *bounds;	/* temperature range bounds, degrees */
	unsigned int ranges;	/* how many of them */
	const uint8_t *data;	/* what the controller reads */
	size_t len;
};

uint32_t wf_size_from_head(const uint8_t head[16]);	/* 0: not a waveform */
const char *wf_check(const uint8_t *file, size_t size, struct wf_info *w);	/* NULL: good */
unsigned int wf_temp_index(const struct wf_info *w, int celsius);
bool temp_plausible(int celsius);

/* the TPS65185: the registers used, and what may be written to them */
#define TPS_TMST_VALUE	0x00
#define TPS_ENABLE	0x01
#define TPS_VADJ	0x02
#define TPS_VCOM1	0x03
#define TPS_VCOM2	0x04
#define TPS_TMST1	0x0d

#define TPS_ENABLE_V3P3		0x20
#define TPS_ENABLE_VCOM		0x10
#define TPS_VADJ_15V		0x03
#define TPS_VCOM2_PROG		0x40	/* programs the chip's memory: never */
#define TPS_VCOM2_ACQ		0x80
#define TPS_VCOM2_HIZ		0x20
#define TPS_TMST1_READ		0x80
#define TPS_TMST1_DONE		0x20

bool tps_write_allowed(uint8_t reg, uint8_t val);
uint8_t tps_vcom2_value(uint8_t now, unsigned int sel);
/* registers count 10 mV. Returns what to write, 0 to refuse */
unsigned int vcom_select(unsigned int stored_sel, int offset_mv);

/* the EPDC's timing registers for this panel, and its clock dividers */
struct panel_reg {
	uint32_t off, val;
};

#define PANEL_TIMING_REGS	12
unsigned int panel_timing_regs(struct panel_reg *r);
/* 480 MHz USB PLL: AXI /3, pixel /6. The new values of CHSCCDR, CSCDR2, CBCMR */
void panel_clock_regs(uint32_t *chsccdr, uint32_t *cscdr2, uint32_t *cbcmr);

/*
 * What is left for the kernel in memory reserved in both device trees: this, then the
 * panel's pixels as it scans them, a grey byte each. The same as struct mxc_epdc_picture
 * of our Linux driver (drivers/gpu/drm/mxc-epdc). Little endian.
 */
struct panel_picture {
	uint8_t magic[8];
	uint32_t version, width, height;
	uint32_t crc;			/* CRC-32 of version, width, height and the pixels */
	uint8_t reserved[40];
};

#define PANEL_PICTURE_MAGIC	"EPDCPICT"
#define PANEL_PICTURE_VERSION	1
#define PANEL_PICTURE_SIZE	0x180000

/* a backend. Strings are reasons to draw nothing; NULL is success. */
struct panel_ops {
	const char *(*init)(void);		/* everything but the high voltage */
	const char *(*start)(const uint8_t *native);	/* power up and draw; off on failure */
	bool (*done)(void);
	void (*off)(void);			/* after done */
	void (*abort)(void);			/* a drawing that never ended */
	void (*quiesce)(void);			/* before the kernel takes over */
	bool (*marked)(void);			/* a drawing didn't finish */
	int (*mark)(bool on);			/* 0: written and read back */
};

extern const struct panel_ops glassine_panel_backend;
extern unsigned long glassine_panel_sim;	/* the stand-in's mode, from the image */

void glassine_panel_install(void);	/* the graphics output, unless marked */
void glassine_panel_forget(void);	/* at every start: no picture for the kernel yet */
void glassine_panel_finish(void);	/* wait for the drawing, switch off */

#endif
