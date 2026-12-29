/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The first instructions, before U-Boot's own: the watchdog restarts the device 60 s
 * from here unless the system takes it over. In a trial build the Home light goes on
 * too, and on-chip memory says that this ran.
 */
#include <linux/linkage.h>

ENTRY(save_boot_params)
	ldr	r4, =0x020bc000		@ WDOG1: 60 s, no external reset output
	ldr	r5, =0x7734
	strh	r5, [r4]
	ldr	r5, =0x5555
	strh	r5, [r4, #2]
	ldr	r5, =0xaaaa
	strh	r5, [r4, #2]

#ifdef CONFIG_NTX_IRAM_LOG
	ldr	r4, =0x00908000		@ the log: magic, length, "entry\n"
	ldr	r5, =0x474c4f47
	str	r5, [r4]
	mov	r5, #8
	str	r5, [r4, #4]
	ldr	r5, =0x72746e65
	str	r5, [r4, #8]
	ldr	r5, =0x0a202079
	str	r5, [r4, #12]

	ldr	r4, =0x020ac000		@ GPIO5: the Home light (10), active low
	ldr	r5, [r4]
	bic	r5, r5, #(1 << 10)
	str	r5, [r4]
	ldr	r5, [r4, #4]
	orr	r5, r5, #(1 << 10)
	str	r5, [r4, #4]
#endif
	b	save_boot_params_ret
ENDPROC(save_boot_params)
