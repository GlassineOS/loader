// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The panel's logic without any hardware access, so that the host can test it
 * (base/test/panel_test.c). Register values, the waveform checks and the VCOM
 * rules follow our Linux drivers (mxc-epdc, tps65185).
 */
#include <glassine_panel.h>

/* the splash format's luma, in the 16 levels the waveform takes */
uint8_t panel_grey(uint8_t r, uint8_t g, uint8_t b)
{
	return ((77 * r + 150 * g + 29 * b + 128) >> 8) & 0xf0;
}

/* portrait (u, v) is native (x, y) = (v, PANEL_H - 1 - u) */
void panel_rotate(const uint8_t *ui, uint8_t *native)
{
	unsigned int u, v;

	for (v = 0; v < UI_H; v++)
		for (u = 0; u < UI_W; u++)
			native[(PANEL_H - 1 - u) * PANEL_W + v] = ui[v * UI_W + u];
}

static uint32_t le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

uint32_t wf_size_from_head(const uint8_t head[16])
{
	static const uint8_t magic[8] = { 0xff, 0xf5, 0xaf, 0xff, 0x78, 0x56, 0x34, 0x12 };
	uint32_t size;
	int i;

	for (i = 0; i < 8; i++)
		if (head[i] != magic[i])
			return 0;
	size = le32(head + 8);
	return size >= WF_MIN && size <= WF_MAX ? size : 0;
}

/*
 * The layout is the controller's (.wrf): a 48-byte header, the temperature bounds
 * (one more than there are ranges), then the data: a table of 8-byte entries, one a
 * mode, each the offset in the data of that mode's table of 8-byte entries, one a
 * temperature range, each the offset of a waveform.
 */
const char *wf_check(const uint8_t *file, size_t size, struct wf_info *w)
{
	unsigned int luts, modes, ranges, i;
	size_t at;
	uint32_t table, wave;

	if (size < WF_MIN || size > WF_MAX)
		return "the waveform's size";
	luts = file[36];
	modes = file[37] + 1u;
	ranges = file[38] + 1u;
	if (modes <= WF_GC16 || modes > 64 || ranges > 64)
		return "the waveform's mode or temperature count";
	/* the working buffer's layout is known for 5-bit states only */
	if ((luts & 0xc) != 0x4)
		return "not a 5-bit waveform";
	for (i = 1; i < ranges; i++)
		if (file[48 + i] <= file[48 + i - 1])
			return "the waveform's temperatures don't rise";
	at = 48 + ranges + 1;
	w->bounds = file + 48;
	w->ranges = ranges;
	w->data = file + at;
	w->len = size - at;
	table = le32(w->data + 8 * WF_GC16);
	if (table < 8 * modes || table > w->len - 8 * ranges)
		return "the waveform's GC16 table";
	for (i = 0; i < ranges; i++) {
		wave = le32(w->data + table + 8 * i);
		if (wave < 8 * modes || wave > w->len - 8)
			return "a GC16 waveform outside the file";
	}
	return NULL;
}

/* as the Linux driver: the range that holds it, else the first or the last */
unsigned int wf_temp_index(const struct wf_info *w, int celsius)
{
	unsigned int i;

	for (i = 0; i + 1 < w->ranges; i++)
		if (celsius >= w->bounds[i] && celsius < w->bounds[i + 1])
			return i;
	return celsius < w->bounds[0] ? 0 : w->ranges - 1;
}

bool temp_plausible(int celsius)
{
	return celsius >= -10 && celsius <= 60;
}

bool tps_write_allowed(uint8_t reg, uint8_t val)
{
	switch (reg) {
	case TPS_ENABLE:
		/* never ACTIVE or STANDBY: the rails follow the PWRUP pin */
		return !(val & 0xc0);
	case TPS_VADJ:
		return (val & 0x07) == TPS_VADJ_15V;
	case TPS_VCOM1:
		return true;
	case TPS_VCOM2:
		return !(val & (TPS_VCOM2_PROG | TPS_VCOM2_ACQ | TPS_VCOM2_HIZ));
	case TPS_TMST1:
		return true;
	default:
		return false;
	}
}

uint8_t tps_vcom2_value(uint8_t now, unsigned int sel)
{
	return (now & ~(TPS_VCOM2_PROG | TPS_VCOM2_ACQ | TPS_VCOM2_HIZ | 1)) |
	       ((sel >> 8) & 1);
}

unsigned int vcom_select(unsigned int stored_sel, int offset_mv)
{
	int mv = stored_sel * 10;

	/* what the chip holds when nobody stored its panel's value in it */
	if (mv == 1250 || offset_mv < 0 || offset_mv > 500)
		return 0;
	mv += offset_mv;
	if (mv < 500 || mv > 4000)
		return 0;
	return mv / 10;
}

/*
 * The vendor's mode for this panel as our Linux device tree has it: porches 16/102,
 * sync 28, vertical 4/4/2, three source drivers.
 */
unsigned int panel_timing_regs(struct panel_reg *r)
{
	const struct panel_reg t[PANEL_TIMING_REGS] = {
		{ 0x040, PANEL_H << 16 | PANEL_W },		/* RES */
		{ 0x0a0, 100 << 16 | 200 << 8 | 100 },		/* FIFOCTRL */
		{ 0x200, 4 << 16 | 2 },	/* TCE_CTRL: hold-off, 4 pixels a clock */
		{ 0x260, 28 << 16 | 28 },			/* HSCAN1 */
		{ 0x280, 102 << 16 | 16 },			/* HSCAN2 */
		{ 0x2a0, 4 << 16 | 4 << 8 | 2 },		/* VSCAN */
		{ 0x2c0, 10u << 24 | 20 << 16 | 10 << 8 | 20 },	/* OE */
		{ 0x310, 562 << 16 | 662 },			/* TIMING2 */
		{ 0x320, 0 << 16 | 225 },			/* TIMING3 */
		/* SDCFG: hold, shift right, 3 CE, flipped pixels, width per CE */
		{ 0x220, 0x200000 | 0x100000 | 3 << 16 | 0x4000 | PANEL_W / 3 },
		{ 0x240, 0x10 },				/* GDCFG: GDRL */
		{ 0x2e0, 0x2 | 0x4 | 0x8 },			/* POLARITY */
	};
	unsigned int i;

	for (i = 0; i < PANEL_TIMING_REGS; i++)
		r[i] = t[i];
	return PANEL_TIMING_REGS;
}

void panel_clock_regs(uint32_t *chsccdr, uint32_t *cscdr2, uint32_t *cbcmr)
{
	/* select bits 17:15 = 1 (the USB PLL), divider bits 14:12 = n - 1 */
	*chsccdr = (*chsccdr & ~(0x3fu << 12)) | 1 << 15 | 2 << 12;
	*cscdr2 = (*cscdr2 & ~(0x3fu << 12)) | 1 << 15 | 5 << 12;
	*cbcmr &= ~(7u << 23);		/* the pixel clock's second divider: 1 */
}
