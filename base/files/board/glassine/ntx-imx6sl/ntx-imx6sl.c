// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Netronix i.MX6SL e-readers, started by the maker's bootloader: memory, clocks
 * and voltages are set up already and stay as they are.
 */
#include <asm/arch/sys_proto.h>
#include <asm/global_data.h>

DECLARE_GLOBAL_DATA_PTR;

int dram_init(void)
{
	gd->ram_size = imx_ddr_size();
	return 0;
}

int board_init(void)
{
	return 0;
}
