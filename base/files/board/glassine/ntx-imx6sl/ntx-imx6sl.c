// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Netronix i.MX6SL e-readers, started by the maker's bootloader: memory, clocks
 * and voltages are set up already and stay as they are.
 */
#include <asm/arch/sys_proto.h>
#include <asm/global_data.h>

DECLARE_GLOBAL_DATA_PTR;

#ifdef CONFIG_NTX_IRAM_LOG
void iram_log(const char *s, int n);
#define MARK(s) iram_log(s "\n", sizeof(s))
#else
#define MARK(s)
#endif

int dram_init(void)
{
	MARK("dram_init");
	gd->ram_size = imx_ddr_size();
	return 0;
}

int board_init(void)
{
	MARK("board_init");
	return 0;
}
