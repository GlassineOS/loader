// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Host tests of the panel's logic (base/files/cmd/glassine_panel_logic.c). Every
 * waveform and voltage here is invented.
 *
 *   cc -I base/files/include base/test/panel_test.c base/files/cmd/glassine_panel_logic.c
 */
#include <glassine_panel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24;
}

#define SIZE	(200 * 1024)
#define RANGES	4
#define MODES	4
#define DATA	(48 + RANGES + 1)	/* where the data starts */
#define TABLE	1000			/* the GC16 temperature table, in the data */

/* a made-up waveform in the controller's layout */
static uint8_t *invented(void)
{
	static uint8_t f[SIZE];
	int i;

	memset(f, 0, sizeof(f));
	f[36] = 0x04;
	f[37] = MODES - 1;
	f[38] = RANGES - 1;
	for (i = 0; i <= RANGES; i++)
		f[48 + i] = 5 + 10 * i;		/* 5 15 25 35 45 */
	put32(f + DATA + 8 * WF_GC16, TABLE);
	for (i = 0; i < RANGES; i++)
		put32(f + DATA + TABLE + 8 * i, 5000 + 1000 * i);
	return f;
}

static void geometry(void)
{
	uint8_t *ui = calloc(UI_W, UI_H), *n = calloc(PANEL_W, PANEL_H);
	unsigned int u, v, seen = 0;

	CHECK(UI_W == 1072 && UI_H == 1448);
	/* the panel's left edge is at the top: top left is native bottom left */
	ui[0] = 1;				/* portrait top left */
	ui[UI_W - 1] = 2;			/* top right */
	ui[(UI_H - 1) * UI_W] = 3;		/* bottom left */
	ui[UI_H * UI_W - 1] = 4;		/* bottom right */
	ui[10 * UI_W + 20] = 5;
	panel_rotate(ui, n);
	CHECK(n[(PANEL_H - 1) * PANEL_W] == 1);
	CHECK(n[0] == 2);
	CHECK(n[PANEL_H * PANEL_W - 1] == 3);
	CHECK(n[PANEL_W - 1] == 4);
	CHECK(n[(PANEL_H - 1 - 20) * PANEL_W + 10] == 5);
	for (v = 0; v < PANEL_H; v++)
		for (u = 0; u < PANEL_W; u++)
			seen += n[v * PANEL_W + u] != 0;
	CHECK(seen == 5);
	CHECK(panel_grey(0, 0, 0) == 0 && panel_grey(255, 255, 255) == 0xf0);
	CHECK(panel_grey(128, 128, 128) == 0x80);
	CHECK(panel_grey(255, 0, 0) == 0x40 && panel_grey(0, 255, 0) == 0x90);
	free(ui);
	free(n);
}

static void waveform(void)
{
	uint8_t head[16] = { 0xff, 0xf5, 0xaf, 0xff, 0x78, 0x56, 0x34, 0x12 };
	struct wf_info w;
	uint8_t *f;
	int i;

	put32(head + 8, SIZE);
	CHECK(wf_size_from_head(head) == SIZE);
	for (i = 0; i < 8; i++) {
		head[i] ^= 1;
		CHECK(!wf_size_from_head(head));
		head[i] ^= 1;
	}
	put32(head + 8, WF_MIN - 1);
	CHECK(!wf_size_from_head(head));
	put32(head + 8, WF_MAX + 1);
	CHECK(!wf_size_from_head(head));

	CHECK(!wf_check(invented(), SIZE, &w));
	CHECK(w.ranges == RANGES && w.bounds[0] == 5);
	CHECK(w.len == SIZE - DATA);
	CHECK(wf_temp_index(&w, -3) == 0 && wf_temp_index(&w, 5) == 0);
	CHECK(wf_temp_index(&w, 14) == 0 && wf_temp_index(&w, 15) == 1);
	CHECK(wf_temp_index(&w, 34) == 2 && wf_temp_index(&w, 35) == 3);
	CHECK(wf_temp_index(&w, 60) == 3);
	CHECK(temp_plausible(21) && !temp_plausible(-11) && !temp_plausible(61));

	CHECK(wf_check(invented(), WF_MIN - 1, &w));
	f = invented(); f[36] = 0x00; CHECK(wf_check(f, SIZE, &w));	/* 4-bit */
	f = invented(); f[37] = WF_GC16 - 1; CHECK(wf_check(f, SIZE, &w));
	f = invented(); f[37] = 200; CHECK(wf_check(f, SIZE, &w));
	f = invented(); f[38] = 100; CHECK(wf_check(f, SIZE, &w));
	f = invented(); f[50] = f[49]; CHECK(wf_check(f, SIZE, &w));
	f = invented(); put32(f + DATA + 8 * WF_GC16, 0); CHECK(wf_check(f, SIZE, &w));
	f = invented(); put32(f + DATA + 8 * WF_GC16, SIZE); CHECK(wf_check(f, SIZE, &w));
	f = invented(); put32(f + DATA + 8 * WF_GC16, 0xfffffff0); CHECK(wf_check(f, SIZE, &w));
	for (i = 0; i < RANGES; i++) {
		f = invented(); put32(f + DATA + TABLE + 8 * i, 0); CHECK(wf_check(f, SIZE, &w));
		f = invented(); put32(f + DATA + TABLE + 8 * i, SIZE - DATA - 7); CHECK(wf_check(f, SIZE, &w));
	}
}

static void power_chip(void)
{
	unsigned int reg, val, now, sel;

	/* invented chip values, in 10 mV, with an invented offset */
	CHECK(vcom_select(100, 200) == 120);
	CHECK(vcom_select(300, 0) == 300);
	CHECK(vcom_select(125, 200) == 0);	/* the chip's unprogrammed default */
	CHECK(vcom_select(0, 200) == 0);
	CHECK(vcom_select(29, 200) == 0 && vcom_select(30, 200) == 50);
	CHECK(vcom_select(400, 0) == 400 && vcom_select(401, 0) == 0);
	CHECK(vcom_select(511, 0) == 0);
	CHECK(vcom_select(100, -1000) == 0 && vcom_select(100, 600) == 0);

	/* whatever is read, what is written back can't program the chip */
	for (now = 0; now < 256; now++)
		for (sel = 0; sel < 512; sel++) {
			val = tps_vcom2_value(now, sel);
			if ((val & 0xe0) || (val & 1) != sel >> 8 || (val & 0x1e) != (now & 0x1e) ||
			    !tps_write_allowed(TPS_VCOM2, val)) {
				CHECK(!"vcom2");
				return;
			}
		}
	for (reg = 0; reg < 256; reg++)
		for (val = 0; val < 256; val++) {
			bool ok = tps_write_allowed(reg, val);

			if (reg == TPS_VCOM2 && (val & TPS_VCOM2_PROG))
				CHECK(!ok);
			/* the sequence registers and all others are never written */
			if (reg != TPS_ENABLE && reg != TPS_VADJ && reg != TPS_VCOM1 &&
			    reg != TPS_VCOM2 && reg != TPS_TMST1)
				CHECK(!ok);
			/* no rail voltage but 15 V */
			if (reg == TPS_VADJ && ok)
				CHECK((val & 7) == 3);
		}
}

static void controller(void)
{
	struct panel_reg r[PANEL_TIMING_REGS];
	uint32_t a = 0xffffffff, b = 0xffffffff, c = 0xffffffff;
	unsigned int n = panel_timing_regs(r), i, found = 0;
	const struct panel_reg want[] = {
		{ 0x040, 1072u << 16 | 1448 },
		{ 0x260, 0x001c001c }, { 0x280, 0x00660010 }, { 0x2a0, 0x00040402 },
		{ 0x220, 0x003341e2 },			/* 482 pixels a CE */
	};

	CHECK(n == PANEL_TIMING_REGS);
	for (i = 0; i < n; i++) {
		unsigned int k;

		for (k = 0; k < sizeof(want) / sizeof(*want); k++)
			if (r[i].off == want[k].off) {
				CHECK(r[i].val == want[k].val);
				found++;
			}
	}
	CHECK(found == sizeof(want) / sizeof(*want));
	panel_clock_regs(&a, &b, &c);
	CHECK(a == 0xfffcafff && b == 0xfffcdfff);
	CHECK(c == 0xfc7fffff);
}

int main(void)
{
	geometry();
	waveform();
	power_chip();
	controller();
	printf("panel logic: %s\n", fails ? "FAILED" : "ok");
	return fails != 0;
}
