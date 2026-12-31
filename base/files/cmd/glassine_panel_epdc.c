// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * One full GC16 update through the i.MX6SL's EPDC, with its panel powered by a
 * TPS65185 (base/docs/panel.md). Register use and the order of the power steps
 * are those of our Linux drivers: drivers/gpu/drm/mxc-epdc (Copyright 2020
 * Andreas Kemnade, from Freescale's EPDC driver) and drivers/regulator/tps65185.c
 * (Copyright 2025 Andreas Kemnade). Every wait has a limit.
 */
#include <blk.h>
#include <cpu_func.h>
#include <dm.h>
#include <glassine_panel.h>
#include <i2c.h>
#include <malloc.h>
#include <memalign.h>
#include <part.h>
#include <asm/cache.h>
#include <time.h>
#include <asm/gpio.h>
#include <asm/io.h>
#include <asm/arch/clock.h>
#include <dm/device-internal.h>
#include <dm/pinctrl.h>
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/string.h>

#define EPDC		0x020f4000
#define CTRL		0x000
#define CTRL_SET	0x004
#define CTRL_CLR	0x008
#define  CTRL_SFTRST	0x80000000
#define  CTRL_CLKGATE	0x40000000
#define WVADDR		0x020
#define WB_ADDR		0x030
#define FORMAT		0x050
#define  FORMAT_P5N	0x500
#define UPD_ADDR	0x100
#define UPD_STRIDE	0x110
#define UPD_CORD	0x120
#define UPD_SIZE	0x140
#define UPD_CTRL	0x160
#define  UPD_FULL	0x1
#define UPD_FIXED	0x180
#define TEMP		0x1a0
#define IRQ_MASK1_SET	0x3c4
#define IRQ_MASK1_CLR	0x3c8
#define IRQ_MASK2_CLR	0x3d8
#define IRQ1		0x3e0
#define IRQ1_CLR	0x3e8
#define IRQ2_CLR	0x3f8
#define IRQ_MASK_SET	0x404
#define IRQ_MASK_CLR	0x408
#define IRQ_CLR		0x428
#define  IRQ_WB_DONE	0x10000
#define STATUS_LUTS	0x440
#define STATUS_LUTS2	0x450
#define STATUS		0x4a0
#define GPIO		0x700
#define VERSION		0x7f0
#define WB_ADDR_TCE	0xc10

#define CCM		0x020c4000
#define CBCMR		(CCM + 0x18)
#define CHSCCDR		(CCM + 0x34)
#define CSCDR2		(CCM + 0x38)
#define CCGR3		(CCM + 0x74)
#define  CCGR3_EPDC	(3 << 4 | 3 << 10)		/* AXI, pixel */
#define  CCGR3_DISP	(CCGR3_EPDC | 3 << 2 | 3 << 6 | 3 << 8)	/* with PXP, LCDIF */
#define PLL_USB		0x020c8010
#define  PLL_LOCK	BIT(31)
#define  PLL_BYPASS	BIT(16)
#define  PLL_ENABLE	BIT(13)

#define GPC_CNTR	0x020dc000
#define  GPC_DISP_PUP	BIT(5)
#define GPC_DISP_CTRL	0x020dc240

#define LPGPR		0x020cc068
#define  LPGPR_DRAWING	BIT(30)	/* bits 7 and 8 are the maker's bootloader's */

#define TPS_ADDR	0x68
#define TPS_BUS		1	/* i2c2 */

#define WB_WHITE	30	/* 5-bit pixel state, in "was" and "is" */

static struct udevice *panel, *tps;
static struct gpio_desc supply, pwrup, wakeup, vcom_ctrl, pwr_good;
static u8 *upd, *wave;
static u16 *wb;
static struct wf_info wf;
static u8 bounds[64];		/* wf.bounds: the file's are moved over */
static unsigned int vcom_sel;

static u32 rd(u32 reg)
{
	return readl(EPDC + reg);
}

static void wr(u32 reg, u32 val)
{
	writel(val, EPDC + reg);
}

/* wait for (rd(reg) & mask) == want */
static bool wait_reg(u32 reg, u32 mask, u32 want, unsigned int ms)
{
	ulong t = get_timer(0);

	while ((rd(reg) & mask) != want) {
		if (get_timer(t) > ms)
			return false;
		udelay(10);
	}
	return true;
}

static bool wait_pgood(int want, unsigned int ms)
{
	ulong t = get_timer(0);

	while (dm_gpio_get_value(&pwr_good) != want) {
		if (get_timer(t) > ms)
			return false;
		mdelay(1);
	}
	return true;
}

static int tps_read(u8 reg)
{
	return dm_i2c_reg_read(tps, reg);
}

/* every write to the power chip comes through here */
static int tps_write(u8 reg, u8 val)
{
	if (!tps_write_allowed(reg, val))
		return -EPERM;
	return dm_i2c_reg_write(tps, reg, val);
}

static int tps_set(u8 reg, u8 bits)
{
	int v = tps_read(reg);

	return v < 0 ? v : tps_write(reg, v | bits);
}

static int tps_write_vcom(unsigned int sel)
{
	int v2 = tps_read(TPS_VCOM2), a, b;

	if (v2 < 0 || tps_write(TPS_VCOM2, tps_vcom2_value(v2, sel)) ||
	    tps_write(TPS_VCOM1, sel & 0xff))
		return -EIO;
	a = tps_read(TPS_VCOM1);
	b = tps_read(TPS_VCOM2);
	return a < 0 || b < 0 || (a | (b & 1) << 8) != sel ? -EIO : 0;
}

/* this unit's waveform, from the eMMC's protected area (spec 018 FR-011) */
static const char *load_waveform(void)
{
	struct blk_desc *d = blk_get_dev("mmc", 0);
	ALLOC_CACHE_ALIGN_BUFFER(u8, head, 512);
	lbaint_t at = WF_AT / 512, n;
	u32 size;

	if (!d || d->blksz != 512 || blk_dread(d, at - 1, 1, head) != 1)
		return "the eMMC can't be read";
	size = wf_size_from_head(head + 512 - 16);
	if (!size)
		return "no waveform in the eMMC";
	n = DIV_ROUND_UP(size, 512);
	free(wave);
	wave = memalign(4096, n * 512);
	if (!wave || blk_dread(d, at, n, wave) != n)
		return "the waveform can't be read";
	return wf_check(wave, size, &wf);
}

static const char *power_chip(void)
{
	int v1, v2, v, offset_mv;

	/* the maker's picture may have left it on: off first */
	dm_gpio_set_value(&pwrup, 0);
	dm_gpio_set_value(&vcom_ctrl, 0);
	dm_gpio_set_value(&supply, 1);
	mdelay(20);
	enable_i2c_clk(1, TPS_BUS);
	if (!tps && i2c_get_chip_for_busnum(TPS_BUS, TPS_ADDR, 1, &tps))
		return "the power chip doesn't answer";
	if (!wait_pgood(0, 500))
		return "power good stays on";
	/*
	 * Asleep and awake again, the chip loads the VCOM its maker stored in it:
	 * whatever a system before wrote to the registers, the offset is added once.
	 */
	dm_gpio_set_value(&wakeup, 0);
	mdelay(100);
	dm_gpio_set_value(&wakeup, 1);
	mdelay(50);
	v1 = tps_read(TPS_VCOM1);
	v2 = tps_read(TPS_VCOM2);
	if (v1 < 0 || v2 < 0)
		return "VCOM can't be read";
	offset_mv = dev_read_s32_default(panel, "vcom-stored-offset-microvolt", -1000000) / 1000;
	vcom_sel = vcom_select(v1 | (v2 & 1) << 8, offset_mv);
	if (!vcom_sel)
		return "no plausible VCOM in the power chip";
	if (tps_write_vcom(vcom_sel))
		return "VCOM can't be set";
	v = tps_read(TPS_VADJ);
	if (v < 0 || tps_write(TPS_VADJ, (v & ~7) | TPS_VADJ_15V))
		return "the rail voltage can't be set";
	return NULL;
}

static const char *temperature(int *celsius)
{
	ulong t;
	int v;

	v = tps_read(TPS_TMST1);
	if (v < 0 || tps_write(TPS_TMST1, v | TPS_TMST1_READ))
		return "the temperature can't be read";
	mdelay(1);
	t = get_timer(0);
	while ((v = tps_read(TPS_TMST1)) >= 0 && !(v & TPS_TMST1_DONE) && get_timer(t) < 100)
		mdelay(1);
	if (v < 0 || !(v & TPS_TMST1_DONE))
		return "the temperature can't be read";
	v = tps_read(TPS_TMST_VALUE);
	if (v < 0 || !temp_plausible((s8)v))
		return "the temperature isn't plausible";
	*celsius = (s8)v;
	return NULL;
}

static void flush_range(void *p, size_t n)
{
	flush_dcache_range((ulong)p, ALIGN((ulong)p + n, ARCH_DMA_MINALIGN));
}

static void clocks(void)
{
	u32 a = readl(CHSCCDR), b = readl(CSCDR2), c = readl(CBCMR);

	clrbits_le32(CCGR3, CCGR3_EPDC);
	panel_clock_regs(&a, &b, &c);
	writel(a, CHSCCDR);
	writel(b, CSCDR2);
	writel(c, CBCMR);
	setbits_le32(CCGR3, CCGR3_EPDC);
}

static const char *controller(void)
{
	ulong t;
	u32 pll = readl(PLL_USB);
	u32 gates = readl(CCGR3);

	/* the display domain up, as Linux's power domain driver does it */
	setbits_le32(CCGR3, CCGR3_DISP);
	setbits_le32(GPC_DISP_CTRL, 1);
	setbits_le32(GPC_CNTR, GPC_DISP_PUP);
	t = get_timer(0);
	while (readl(GPC_CNTR) & GPC_DISP_PUP) {
		if (get_timer(t) > 10)
			return "the display domain doesn't power up";
		udelay(1);
	}
	udelay(10);
	writel(gates | CCGR3_EPDC, CCGR3);
	/* a drawing the maker's bootloader started is let finish */
	if ((gates & CCGR3_EPDC) && !(rd(CTRL) & (CTRL_SFTRST | CTRL_CLKGATE))) {
		t = get_timer(0);
		while (rd(STATUS_LUTS) || rd(STATUS_LUTS2) || (rd(STATUS) & 3)) {
			if (get_timer(t) > 2000)
				return "the display controller stays busy";
			mdelay(10);
		}
	}
	/* bit 0: the divider; the clocks below assume 480 MHz */
	if (!(pll & PLL_LOCK) || !(pll & PLL_ENABLE) || (pll & (PLL_BYPASS | 1)))
		return "the USB PLL isn't at 480 MHz";
	return NULL;
}

static const char *epdc_init(void)
{
	const char *why;
	int i, celsius;

	why = controller();
	if (why)
		return why;
	why = load_waveform();
	if (why)
		return why;
	/* probing it puts the panel's pins to their idle state */
	if (!panel) {
		if (uclass_get_device_by_driver(UCLASS_NOP, DM_DRIVER_GET(glassine_panel), &panel))
			return "no panel in the device tree";
		if (gpio_request_by_name(panel, "supply-gpios", 0, &supply, GPIOD_IS_OUT | GPIOD_IS_OUT_ACTIVE) ||
		    gpio_request_by_name(panel, "pwrup-gpios", 0, &pwrup, GPIOD_IS_OUT) ||
		    gpio_request_by_name(panel, "wakeup-gpios", 0, &wakeup, GPIOD_IS_OUT | GPIOD_IS_OUT_ACTIVE) ||
		    gpio_request_by_name(panel, "vcom-ctrl-gpios", 0, &vcom_ctrl, GPIOD_IS_OUT) ||
		    gpio_request_by_name(panel, "pwr-good-gpios", 0, &pwr_good, GPIOD_IS_IN)) {
			panel = NULL;
			return "the panel's pins can't be had";
		}
	}
	why = power_chip();
	if (why)
		return why;
	/* asked here too, so that a dry run says whether it works */
	why = temperature(&celsius);
	if (why)
		return why;
	clocks();
	if ((rd(VERSION) >> 24) != 2)
		return "an unknown display controller";
	if (!upd)
		upd = memalign(ARCH_DMA_MINALIGN, ALIGN(PANEL_W * PANEL_H, ARCH_DMA_MINALIGN));
	if (!wb)
		wb = memalign(ARCH_DMA_MINALIGN, ALIGN(PANEL_W * PANEL_H * 2, ARCH_DMA_MINALIGN));
	if (!upd || !wb)
		return "no memory";
	/* what the panel shows is the maker's picture, unknown: taken for white */
	for (i = 0; i < PANEL_W * PANEL_H; i++)
		wb[i] = WB_WHITE << 5 | WB_WHITE;
	flush_range(wb, PANEL_W * PANEL_H * 2);
	memcpy(bounds, wf.bounds, wf.ranges);
	wf.bounds = bounds;
	memmove(wave, wf.data, wf.len);		/* to an aligned start */
	wf.data = wave;
	flush_range(wave, wf.len);
	return NULL;
}

static bool epdc_reset(void)
{
	wr(CTRL_SET, CTRL_SFTRST);
	if (!wait_reg(CTRL, CTRL_CLKGATE, CTRL_CLKGATE, 10))
		return false;
	wr(CTRL_CLR, CTRL_SFTRST);
	wr(CTRL_CLR, CTRL_CLKGATE);
	return wait_reg(CTRL, CTRL_SFTRST | CTRL_CLKGATE, 0, 10);
}

static void quiet(void)
{
	wr(IRQ_MASK_CLR, ~0);
	wr(IRQ_MASK1_CLR, ~0);
	wr(IRQ_MASK2_CLR, ~0);
	wr(IRQ_CLR, ~0);
	wr(IRQ1_CLR, ~0);
	wr(IRQ2_CLR, ~0);
}

static void rails_off(void)
{
	dm_gpio_set_value(&vcom_ctrl, 0);
	dm_gpio_set_value(&pwrup, 0);
	/* no signal into the panel once its supplies are off */
	pinctrl_select_state(panel, "default");
	wait_pgood(0, 500);
	/* the chip's discharge delay: the kernel may drop its supply next */
	mdelay(120);
}

static const char *epdc_start(const u8 *native)
{
	struct panel_reg regs[PANEL_TIMING_REGS];
	const char *why;
	unsigned int i, n;
	int celsius;

	why = temperature(&celsius);
	if (why)
		return why;
	memcpy(upd, native, PANEL_W * PANEL_H);
	flush_range(upd, PANEL_W * PANEL_H);
	if (tps_set(TPS_ENABLE, TPS_ENABLE_V3P3))
		return "the panel's 3.3 V can't be switched on";
	mdelay(2);
	if (!epdc_reset())
		return "the display controller doesn't reset";
	wr(FORMAT, FORMAT_P5N);
	wr(TEMP, wf_temp_index(&wf, celsius));
	n = panel_timing_regs(regs);
	for (i = 0; i < n; i++)
		wr(regs[i].off, regs[i].val);
	wr(0x300, 0);		/* TCE_TIMING1 */
	wr(GPIO, 0);
	quiet();
	wr(WVADDR, (u32)wave);
	wr(WB_ADDR, (u32)wb);
	wr(WB_ADDR_TCE, (u32)wb);

	if (tps_write_vcom(vcom_sel))
		return "VCOM can't be set";
	if (!wait_pgood(0, 500))
		return "power good stays on";
	if (pinctrl_select_state(panel, "epdc"))
		return "the panel's pins can't be set";
	dm_gpio_set_value(&pwrup, 1);
	if (!wait_pgood(1, 200)) {
		rails_off();
		return "the power chip doesn't report power good";
	}
	mdelay(5);
	if (tps_set(TPS_ENABLE, TPS_ENABLE_VCOM)) {
		rails_off();
		return "VCOM can't be switched on";
	}
	dm_gpio_set_value(&vcom_ctrl, 1);

	wr(IRQ_MASK_SET, IRQ_WB_DONE);
	wr(IRQ_MASK1_SET, BIT(0));
	wr(UPD_ADDR, (u32)upd);
	wr(UPD_CORD, 0);
	wr(UPD_SIZE, PANEL_H << 16 | PANEL_W);
	wr(UPD_STRIDE, PANEL_W);
	wr(UPD_FIXED, 0);
	wr(UPD_CTRL, WF_GC16 << 8 | UPD_FULL);	/* LUT 0 */
	return NULL;
}

static bool epdc_done(void)
{
	/* the LUT's own interrupt: it may not have started yet when looked at first */
	return (rd(IRQ1) & BIT(0)) && !(rd(STATUS_LUTS) & BIT(0)) && !(rd(STATUS) & 3);
}

static void epdc_off(void)
{
	rails_off();
	quiet();
}

static void epdc_abort(void)
{
	rails_off();		/* the panel first, then the controller */
	epdc_reset();		/* stops it reading memory */
	quiet();
}

/* out of reset, idle, silent, its clocks off: Linux's driver starts from there */
static void epdc_quiesce(void)
{
	if (!(readl(CCGR3) & CCGR3_EPDC))
		return;
	epdc_reset();
	quiet();
	clrbits_le32(CCGR3, CCGR3_EPDC);
}

static bool epdc_marked(void)
{
	return readl(LPGPR) & LPGPR_DRAWING;
}

static int epdc_mark(bool on)
{
	clrsetbits_le32(LPGPR, LPGPR_DRAWING, on ? LPGPR_DRAWING : 0);
	return epdc_marked() != on;
}

const struct panel_ops glassine_panel_backend = {
	.init = epdc_init,
	.start = epdc_start,
	.done = epdc_done,
	.off = epdc_off,
	.abort = epdc_abort,
	.quiesce = epdc_quiesce,
	.marked = epdc_marked,
	.mark = epdc_mark,
};

static const struct udevice_id ids[] = {
	{ .compatible = "glassine,panel" },
	{ }
};

U_BOOT_DRIVER(glassine_panel) = {
	.name = "glassine_panel",
	.id = UCLASS_NOP,
	.of_match = ids,
};
