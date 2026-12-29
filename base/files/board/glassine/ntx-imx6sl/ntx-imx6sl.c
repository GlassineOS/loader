// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Netronix i.MX6SL e-readers, started by the maker's bootloader: memory, clocks
 * and voltages are set up already and stay as they are.
 */
#include <cpu_func.h>
#include <fdtdec.h>
#include <asm/io.h>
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
	/* not imx_ddr_size(): the memory controller is set up for 1 GiB, 512 MiB are there */
	return fdtdec_setup_mem_size_base();
}

int dram_init_banksize(void)
{
	return fdtdec_setup_memory_banksize();
}

int board_init(void)
{
	MARK("board_init");
	return 0;
}

/* The maker's bootloader mode at the next start: the bit its own restart command sets
 * (SNVS_LPGPR), as Linux does for "reboot bootloader". */
void glassine_nothing_started(void)
{
	if (IS_ENABLED(CONFIG_CMD_FASTBOOT))
		return;		/* the trial build waits on USB instead */
	setbits_le32(0x020cc068, 1 << 8);
	reset_cpu();
}
