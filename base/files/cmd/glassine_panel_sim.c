// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The emulator's stand-in for the panel: it says what reached it, and keeps the
 * mark in a word of RAM that a reset of the machine leaves alone. Its modes, from
 * the image's `panel_sim=`: 1 the drawing never ends, 2 there is no panel.
 */
#include <glassine_panel.h>
#include <stdio.h>
#include <u-boot/crc.h>
#include <linux/kernel.h>
#include <asm/io.h>

#define MARK_AT		0x4f000000
#define MARK		0x4b52414d	/* "MARK" */

unsigned long glassine_panel_sim;

static const char *sim_init(void)
{
	printf("PANEL_SIM init\n");
	return glassine_panel_sim == 2 ? "no panel answers" : NULL;
}

static const char *sim_start(const u8 *native)
{
	printf("PANEL_SIM frame %dx%d crc=%08x\n", PANEL_W, PANEL_H,
	       crc32(0, native, PANEL_W * PANEL_H));
	return NULL;
}

static bool sim_done(void)
{
	return glassine_panel_sim != 1;
}

static void sim_off(void)
{
	printf("PANEL_SIM off\n");
}

static void sim_abort(void)
{
	printf("PANEL_SIM abort\n");
}

static void sim_quiesce(void)
{
	printf("PANEL_SIM quiesce\n");
}

static bool sim_marked(void)
{
	return readl(MARK_AT) == MARK;
}

static int sim_mark(bool on)
{
	writel(on ? MARK : 0, MARK_AT);
	return sim_marked() != on;
}

const struct panel_ops glassine_panel_backend = {
	.init = sim_init,
	.start = sim_start,
	.done = sim_done,
	.off = sim_off,
	.abort = sim_abort,
	.quiesce = sim_quiesce,
	.marked = sim_marked,
	.mark = sim_mark,
};
