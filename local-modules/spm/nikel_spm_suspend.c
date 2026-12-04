// SPDX-License-Identifier: GPL-2.0-only
/*
 * MT6797: suspend with the vendor's SPM ("PCM") firmware. Takes over the last
 * step of the "deep" suspend through mt6797_sleep_enter_hook: called with
 * interrupts off and only cpu0 online. This started as a test module and
 * still carries its switches.
 *
 * Defaults = the state that works: firmware outputs connected (io_en 0x81),
 * only the SPM interrupt may wake the CPU, vendor debug flags minus bus-clock
 * and DDRPHY (0xd02bb: CPU and infra stay powered), stock's one-time init
 * values while loaded. With those the never-started modem reads as requesting
 * 26 MHz (md_src_req 0x6d), which keeps that clock on: with it really off the
 * phone does not wake (open). 34 mA instead of 74 mA with Wi-Fi off.
 * "armed" must be 1 for the hook to do anything but a plain WFI.
 * The PCM watchdog (timer + 30 s) resets the SoC if nothing comes back.
 */
#include <linux/bitfield.h>
#include <linux/arm-smccc.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/irq.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/suspend.h>
#include <linux/soc/mediatek/mt6797-sleep.h>
#include <dt-bindings/clock/mt6797-clk.h>
#include <dt-bindings/interrupt-controller/arm-gic.h>

#include <asm/barrier.h>

/* cpu_do_idle() is not exported; no pseudo-NMIs here, so this is all it does */
static void spm_wfi(void)
{
	dsb(sy);
	wfi();
}

#define SPM_BASE		0x10006000
#define POWERON_CONFIG_EN	0x000
#define PCM_CON0		0x018
#define  PCM_KICK_L		BIT(0)
#define  IM_KICK_L		BIT(1)
#define  PCM_CK_EN		BIT(2)
#define  EN_IM_SLEEP_DVS	BIT(3)
#define  PCM_SW_RESET		BIT(15)
#define PCM_CON1		0x01c
#define  MIF_APBEN		BIT(3)
#define  IM_NONRP_EN		BIT(6)
#define  PCM_WDT_EN		BIT(8)
#define  PCM_WDT_WAKE_MODE	BIT(9)
#define  SRAM_SLEEP_B		BIT(10)
#define  SRAM_ISOINT_B		BIT(11)
#define  EVENT_LOCK_EN		BIT(12)
#define  SCP_APB_INTERNAL_EN	BIT(14)
#define PCM_IM_PTR		0x020
#define PCM_IM_LEN		0x024
#define PCM_PWR_IO_EN		0x02c
#define PCM_IM_HOST_RW_PTR	0x038
#define  IM_HOST_EN		BIT(31)
#define PCM_IM_HOST_RW_DAT	0x03c
#define SPM_POWER_ON_VAL0	0x004
#define SPM_POWER_ON_VAL1	0x008
#define SPM_CLK_CON		0x00c
#define  SPM_LOCK_INFRA_DCM	BIT(5)
#define  CC_SRCLKENA_MASK_0	BIT(6)
#define SPM_AP_STANDBY_CON	0x014
#define  PCM_TIMER_EN		BIT(5)
#define PCM_REG_DATA_INI	0x028
#define  PCM_RF_SYNC_R0		BIT(16)
#define  PCM_RF_SYNC_R7		BIT(23)
#define PCM_TIMER_VAL		0x030
#define PCM_EVENT_VECTOR(n)	(0x040 + 4 * (n))
#define SPM_CPU_WAKEUP_EVENT	0x0b0
#define SPM_IRQ_MASK		0x0b4
#define  ISRM_TWAM		BIT(2)
#define  ISRM_RET_IRQ_AUX	GENMASK(17, 9)
#define SPM_SRC_REQ		0x0b8
#define SPM_SRC_MASK		0x0bc
#define SPM_SRC2_MASK		0x0c0
#define SPM_WAKEUP_EVENT_MASK	0x0c4
#define PCM_REG_DATA(n)		(0x100 + 4 * (n))
#define PCM_REG12_EXT_DATA	0x144
#define SPM_IRQ_STA		0x158
#define  ISRS_PCM_RETURN	BIT(3)
#define SPM_WAKEUP_STA		0x15c
#define SUBSYS_IDLE_STA		0x170
#define CPU_IDLE_STA		0x174
#define SPM_MAS_PAUSE_MASK_B	0x408
#define SPM_MAS_PAUSE2_MASK_B	0x40c
#define SPM_BSI_D0_SR		0x41c
#define SPM_BSI_D1_SR		0x420
#define SPM_BSI_D2_SR		0x424
#define MPx_CPUy_WFI_EN(i)	(0x540 + 4 * (i))
#define SPM_SW_FLAG		0x600
#define SPM_SW_DEBUG		0x604
#define SPM_SW_RSV_0		0x608
/* vendor suspend_ctrl without SCP */
#define SUSPEND_AP_STANDBY_CON	0x04080011
#define SUSPEND_SRC_REQ		0x00000040
#define SUSPEND_SRC_MASK	0x10aa007e
#define SUSPEND_SRC2_MASK	0x00f1001f
#define SUSPEND_WAKE_SRC	0x0f47c5e5
/* DIS_CPU_PDN, INFRA_PDN, DDRPHY_PDN, VCORE_DVS, VCORE_DFS, DPD, BUS_CLOCK_OFF, VPROC_VSRAM_DVS */
#define STAGE3_FLAGS		(GENMASK(6, 0) | BIT(9))
#define SPM_SW_INT_CLEAR	0x094
#define PCM_REG1_DATA		0x104
#define PCM_FSM_STA		0x17c
#define  PCM_FSM_STA_IDLE	0x00048490
#define SPM_KEY			(0xb16 << 16)

#define SPM_CLK_SETTLE		0x010
#define  SYS_SETTLE_SEL		BIT(4)
#define SPM_SYSCLK_SETTLE	99
#define PCM_WDT_VAL		0x034
#define  PCM_PWRIO_EN_R0	BIT(0)
#define  PCM_PWRIO_EN_R7	BIT(7)
#define PCM_WDT_TIMEOUT		(30 * 32768)
#define PCM_TIMER_MAX		(0xffffffff - PCM_WDT_TIMEOUT)

#define SPM_SW_RSV_5		0x61c
#define  SPM_VCORE_STA_MASK	(0x3 << 23)	/* 3 HPM, 2 LPM, 0 ULPM */
#define SPM_PASR_DPD_1		0x634		/* dummy-read address, rank 0 */
#define SPM_PASR_DPD_2		0x638		/* dummy-read address, rank 1 */
#define DRAM_RANK0_START	0x40000000
#define DRAM_RANK1_START	0xa0000000	/* preloader log: rank 0 is 0x60000000 long */
#define DDRPHY_BASE		0x1000f000
#define DDRPHY_SHUFFLE		0x63c		/* 0 HPM, 1 LPM, else ULPM */

/*
 * Set once by the vendor clock driver (stock values confirmed on the phone): which PLLs the sleep controller switches, and the
 * sleep clock control of topckgen. Mainline leaves the bootloader's values.
 */
#define APMIXED_BASE		0x1000c000
#define AP_PLL_CON3		0x0c
#define  AP_PLL_CON3_SLEEP	0x00044440
#define AP_PLL_CON4		0x10
#define  AP_PLL_CON4_SLEEP	0x0000000c
#define TOPCKGEN_BASE		0x10000000
#define CLK_SCP_CFG_0		0x200
#define  CLK_SCP_CFG_0_SLEEP	0x00000fff
#define CLK_SCP_CFG_1		0x204
#define  CLK_SCP_CFG_1_SLEEP	0x00000007

/* infracfg_ao clock gates: set, clear, status per bank (clk-mt6797.c) */
#define INFRACFG_BASE		0x10001000
static const u16 infra_cg[3][3] = {
	{ 0x080, 0x084, 0x090 }, { 0x088, 0x08c, 0x094 }, { 0x0a8, 0x0ac, 0x0b0 },
};

/*
 * One-time writes of the stock kernel's spm_module_init() and clk_buf_init()
 * that mainline lacks. They matter once
 * 26 MHz really goes off: the SPM's own clock requests, the hand-over of the
 * little clusters' clock and ARMPLL to the sleep controller, and the AFC DAC
 * word the firmware sends to the crystal oscillator in the RF chip on wake.
 */
#define  SPM_CLK_CON_INIT	0x0801104c
#define LITTLE_CLK_CON		0x2c4
#define  LITTLE_CLK_CON_INIT	0x1f
#define SPM_BSI_EN_SR		0x414
#define  AFC_DAC_DEFAULT	0x02a80008
#define INFRA_BSI_TIMER		0x230		/* infracfg_ao */
#define  INFRA_BSI_TIMER_EN	BIT(16)
#define INFRA_MISC		0xf00
#define  INFRA_MD_SRC_REQ	GENMASK(31, 24)
#define  INFRA_MD_SRC_REQ_STOCK	0x6d
#define MD1_PWR_CON		0x320
#define C2K_PWR_CON		0x328
#define CONN_PWR_CON		0x32c
#define SPM_FLAG_DIS_MD_INFRA_PDN BIT(7)

/*
 * pwrap command slots the firmware triggers through SPM_DVFS_CON. With our
 * flags it uses only 12 (on the way into 26 MHz-off) and 13 (on the way out):
 * the buck low-Iq bit in VCORE_ANA_CON7, as in the stock SUSPEND table. Empty
 * slots would write 0 to PMIC register 0 (thermal shutdown control).
 */
#define PWRAP_BASE		0x1000d000
#define PWRAP_DVFS_ADR(n)	(0x10c + 8 * (n))
#define PWRAP_DVFS_WDATA(n)	(0x110 + 8 * (n))
#define PWRAP_WACS3_RDATA	0x0b8
#define PWRAP_WACS3_VLDCLR	0x0bc
#define PMIC_VCORE_ANA_CON7	0x045c
#define  PMIC_LOW_IQ		BIT(1)
#define SPM_WAKEUP_MISC		0x164
#define SPM_DVFS_CON		0x400

#define GICD_BASE		0x19000000
#define GICD_ISENABLER(n)	(0x100 + 4 * (n))
#define GICD_ICENABLER(n)	(0x180 + 4 * (n))
#define GIC_SPI_REGS		10	/* enable registers 1..9: SPI 0..287 */
#define SPM_SPI			180

#define MCUCFG_BASE		0x10220000

static char *fw_name = "mediatek/mt6797/pcm_suspend.bin";
module_param(fw_name, charp, 0444);
static uint io_en = 0x81;
module_param(io_en, uint, 0644);
/* debug-light: no infra, DDRPHY power-down, no Vcore DVS/DFS, no DPD, bus clock on,
 * no Vproc/Vsram DVS; SYSRAM awake; segment 2; fixed sleep voltage (no thermal loop).
 * Bit 0 (DIS_CPU_PDN) is clear: the CPU is powered off, see cpu_pdn. */
static uint flags = 0xd02ba;
module_param(flags, uint, 0644);
/*
 * SPM_SRC_REQ: resources the kernel asks the firmware to keep. Bit 0 apsrc,
 * 1 26 MHz, 3 infra, 4 vrf18, 7 DDR enable; bit 6 (dvfs_force_down) is the
 * vendor's suspend value. With the connectivity chip up, its own requests
 * hold these anyway; with it off the firmware goes all the way down, which
 * reset the phone (boot 89).
 */
static uint src_req = SUSPEND_SRC_REQ;
module_param(src_req, uint, 0644);
static uint timer_s;	/* PCM timer wake-up; 0: none (the longest the timer can do, ~36 h) */
module_param(timer_s, uint, 0644);
static bool mask_gic = true;
module_param(mask_gic, bool, 0644);
static bool pll_sleep = true;
module_param(pll_sleep, bool, 0444);
MODULE_PARM_DESC(pll_sleep, "apply the vendor's PLL and clock sleep-control values while loaded");
/*
 * Experiment: the vendor kernel leaves the infrastructure clock gates open,
 * mainline closes every unused one (among them infra_dvfs_spm1, the PMIC
 * timer clocks, DRAMC config, SYS_CIRQ). Open them all across the suspend.
 */
static bool infra_ungate;
module_param(infra_ungate, bool, 0644);
/*
 * INFRA_MISC[31:24], the routing of the modems' clock requests. With stock's
 * 0x6d the never-started MD1 reads as requesting 26 MHz (r13 bit 2), which
 * keeps 26 MHz on in suspend; with the bootloader's 0x11 it does not.
 */
static uint md_src_req = INFRA_MD_SRC_REQ_STOCK;
module_param(md_src_req, uint, 0644);
/*
 * The PSCI power state for CPU_SUSPEND, as the stock kernel does it
 * (0x1010000, its "cluster-sleep-0"); clear flag bit 0 (DIS_CPU_PDN) with it.
 *
 * The default is the stock path. With the debug branch the firmware goes
 * through its whole sleep and wake sequence, but CPU0 never runs again after
 * the WFI and the firmware's own watchdog resets the phone 30 s later (every
 * first cycle of a boot, 2026-11-16 to 18); the stock path has not failed.
 */
static uint cpu_pdn = 0x1010000;
module_param(cpu_pdn, uint, 0644);
static bool md_flag = true;
module_param(md_flag, bool, 0644);
/* Program the pwrap command slots at load. Off until a run with them has been seen to wake. */
static bool slots;
module_param(slots, bool, 0444);
/*
 * PCM watchdog margin after the PCM timer, seconds (vendor: 30). The hardware
 * watchdog is 31 s, so with 30 a reset does not tell "never woke" from "woke
 * and hung"; tests use another value.
 */
static uint wdt_s = 30;
module_param(wdt_s, uint, 0644);
/* Carry r7 over into POWER_ON_VAL1 after a cycle, as the module did up to boot 105 */
static bool copy_val1;
module_param(copy_val1, bool, 0644);
/* Progress markers on the console around the WFI (use with console_suspend=N and pstore) */
static bool marks;
module_param(marks, bool, 0644);
#define MARK(n) do { if (marks) pr_emerg("spm4: mark " n "\n"); } while (0)
/* Start value for r0 when POWER_ON_VAL0 is still 0 (first cycle after boot); 0: leave */
static uint val0_first;
module_param(val0_first, uint, 0644);

static bool armed;
module_param(armed, bool, 0644);
MODULE_PARM_DESC(armed, "0: the hook does a plain WFI as without the module");

static struct platform_device *pdev;
static void __iomem *spm, *gicd, *mcucfg, *apmixed, *topck, *infracfg, *pwrap;
static u32 saved_slots[16][2];
static bool slots_set;
static u32 saved_sleep_ctl[9];
static u32 *im;
static dma_addr_t im_dma;
static size_t im_bytes;
static u32 im_words, vec[16];
static int spm_irq;

static const u16 saved_offs[] = {
	SPM_CLK_CON, SPM_CLK_SETTLE, SPM_AP_STANDBY_CON, PCM_CON1, PCM_IM_PTR,
	PCM_IM_LEN, PCM_TIMER_VAL, PCM_WDT_VAL, SPM_IRQ_MASK, SPM_SRC_REQ,
	SPM_SRC_MASK, SPM_SRC2_MASK, SPM_WAKEUP_EVENT_MASK, SPM_MAS_PAUSE_MASK_B,
	SPM_MAS_PAUSE2_MASK_B, SPM_SW_FLAG, SPM_SW_RSV_0,
	MPx_CPUy_WFI_EN(0), MPx_CPUy_WFI_EN(1), MPx_CPUy_WFI_EN(2), MPx_CPUy_WFI_EN(3),
	MPx_CPUy_WFI_EN(4), MPx_CPUy_WFI_EN(5), MPx_CPUy_WFI_EN(6), MPx_CPUy_WFI_EN(7),
	MPx_CPUy_WFI_EN(8), MPx_CPUy_WFI_EN(9),
};

static int spm_reset_pcm(void)
{
	u32 v;

	writel(SPM_KEY | PCM_CK_EN | PCM_SW_RESET, spm + PCM_CON0);
	if (readl_poll_timeout_atomic(spm + PCM_FSM_STA, v,
				      (v & 0x7fffff) == PCM_FSM_STA_IDLE, 1, 5000))
		return -ETIMEDOUT;
	writel(SPM_KEY | PCM_CK_EN, spm + PCM_CON0);
	return 0;
}

/*
 * What the vendor kernel sets once at init for the firmware's memory handling:
 * the DRAM frequency point in use and one address per rank for the dummy read
 * after self-refresh. Mainline leaves "HPM" and address 0 there.
 */
static int spm_dram_info(void)
{
	struct of_phandle_args cs = { .args_count = 1, .args = { CLK_INFRA_DRAMC_CONF } };
	void __iomem *ddrphy;
	struct clk *clk;
	u32 shuf, sta;
	int ret;

	cs.np = of_find_compatible_node(NULL, NULL, "mediatek,mt6797-infracfg");
	if (!cs.np)
		return -ENODEV;
	clk = of_clk_get_from_provider(&cs);
	of_node_put(cs.np);
	if (IS_ERR(clk))
		return PTR_ERR(clk);
	ret = clk_prepare_enable(clk);
	if (ret)
		goto put;
	ddrphy = ioremap(DDRPHY_BASE, 0x1000);
	if (!ddrphy) {
		ret = -ENOMEM;
		goto disable;
	}
	shuf = readl(ddrphy + DDRPHY_SHUFFLE);
	iounmap(ddrphy);

	sta = shuf == 0 ? 3 << 23 : shuf == 1 ? 2 << 23 : 0;
	pr_info("spm4: DRAM shuffle %#x; SW_RSV_5 %#x -> %#x, dummy read %#x/%#x -> %#x/%#x\n",
		shuf, readl(spm + SPM_SW_RSV_5),
		(readl(spm + SPM_SW_RSV_5) & ~SPM_VCORE_STA_MASK) | sta,
		readl(spm + SPM_PASR_DPD_1), readl(spm + SPM_PASR_DPD_2),
		DRAM_RANK0_START, DRAM_RANK1_START);
	if (shuf > 2) {
		ret = -EINVAL;	/* not a plausible read: touch nothing */
		goto disable;
	}
	writel((readl(spm + SPM_SW_RSV_5) & ~SPM_VCORE_STA_MASK) | sta, spm + SPM_SW_RSV_5);
	writel(DRAM_RANK0_START, spm + SPM_PASR_DPD_1);
	writel(DRAM_RANK1_START, spm + SPM_PASR_DPD_2);
disable:
	clk_disable_unprepare(clk);
put:
	clk_put(clk);
	return ret;
}

static void spm_pll_sleep_ctl(bool apply)
{
	if (!pll_sleep)
		return;
	if (apply) {
		saved_sleep_ctl[0] = readl(apmixed + AP_PLL_CON3);
		saved_sleep_ctl[1] = readl(apmixed + AP_PLL_CON4);
		saved_sleep_ctl[2] = readl(topck + CLK_SCP_CFG_0);
		saved_sleep_ctl[3] = readl(topck + CLK_SCP_CFG_1);
		writel(AP_PLL_CON3_SLEEP, apmixed + AP_PLL_CON3);
		writel(AP_PLL_CON4_SLEEP, apmixed + AP_PLL_CON4);
		writel(CLK_SCP_CFG_0_SLEEP, topck + CLK_SCP_CFG_0);
		writel(CLK_SCP_CFG_1_SLEEP, topck + CLK_SCP_CFG_1);
		saved_sleep_ctl[4] = readl(spm + SPM_CLK_CON);
		saved_sleep_ctl[5] = readl(spm + LITTLE_CLK_CON);
		saved_sleep_ctl[6] = readl(spm + SPM_BSI_EN_SR);
		saved_sleep_ctl[7] = readl(infracfg + INFRA_BSI_TIMER);
		saved_sleep_ctl[8] = readl(infracfg + INFRA_MISC);
		writel(saved_sleep_ctl[4] | SPM_CLK_CON_INIT, spm + SPM_CLK_CON);
		writel(saved_sleep_ctl[5] | LITTLE_CLK_CON_INIT, spm + LITTLE_CLK_CON);
		writel(AFC_DAC_DEFAULT, spm + SPM_BSI_EN_SR);
		writel(saved_sleep_ctl[7] | INFRA_BSI_TIMER_EN, infracfg + INFRA_BSI_TIMER);
		writel((saved_sleep_ctl[8] & ~INFRA_MD_SRC_REQ) |
		       (INFRA_MD_SRC_REQ_STOCK << 24), infracfg + INFRA_MISC);
		pr_info("spm4: CLK_CON %#x -> %#x, LITTLE_CLK_CON %#x -> %#x, AFC DAC %#x -> %#x, BSI timer %#x -> %#x, INFRA_MISC %#x -> %#x\n",
			saved_sleep_ctl[4], readl(spm + SPM_CLK_CON),
			saved_sleep_ctl[5], readl(spm + LITTLE_CLK_CON),
			saved_sleep_ctl[6], readl(spm + SPM_BSI_EN_SR),
			saved_sleep_ctl[7], readl(infracfg + INFRA_BSI_TIMER),
			saved_sleep_ctl[8], readl(infracfg + INFRA_MISC));
		pr_info("spm4: AP_PLL_CON3/4 %#x/%#x -> %#x/%#x, CLK_SCP_CFG_0/1 %#x/%#x -> %#x/%#x\n",
			saved_sleep_ctl[0], saved_sleep_ctl[1], readl(apmixed + AP_PLL_CON3),
			readl(apmixed + AP_PLL_CON4), saved_sleep_ctl[2], saved_sleep_ctl[3],
			readl(topck + CLK_SCP_CFG_0), readl(topck + CLK_SCP_CFG_1));
	} else {
		writel(saved_sleep_ctl[0], apmixed + AP_PLL_CON3);
		writel(saved_sleep_ctl[1], apmixed + AP_PLL_CON4);
		writel(saved_sleep_ctl[2], topck + CLK_SCP_CFG_0);
		writel(saved_sleep_ctl[3], topck + CLK_SCP_CFG_1);
		writel(saved_sleep_ctl[4], spm + SPM_CLK_CON);
		writel(saved_sleep_ctl[5], spm + LITTLE_CLK_CON);
		writel(saved_sleep_ctl[6], spm + SPM_BSI_EN_SR);
		writel(saved_sleep_ctl[7], infracfg + INFRA_BSI_TIMER);
		writel(saved_sleep_ctl[8], infracfg + INFRA_MISC);
	}
}

/*
 * PMIC (MT6351) preparation, as spm_suspend_pre_process() of the stock kernel
 * does it, in steps selected by "pmic":
 *  1  follow the SoC's SRCLKEN (TOP_CON hardware modes, which stock has set
 *     all the time), low-power mode under SRCLKEN for the LDOs that stay on,
 *     VA10 switched by SRCLKEN, buck low-Iq, power-good force; PMIC clock
 *     power-down bits when modem and connectivity are off
 *  2  VS1/VS2 sleep mode under SRCLKEN (sleep voltage = normal voltage)
 *  4  Vcore drops to 0.7 V while SRCLKEN is low: voltage selection handed to
 *     SRCLKEN (as stock has it all the time) with the "on" voltage set to
 *     what the software selection is now, sleep voltage 0x10 and the
 *     matching VSLEEP_SEL, which is stock's warm/efuse variant (cold: 0.6 V)
 *  8  the PMIC sleeps while SRCLKEN is low (what makes step 4 take effect)
 *     and can still wake the SoC
 * Steps 2 + 4 + 8 are the default: 17 mA with the RTC alarm waking the phone.
 * Not with step 1: its TOP_CON bit 6 (oscillator select by SRCLKEN) makes
 * the firmware return at once when the PMIC sleeps; the LDO low-power modes
 * of that step measured nothing.
 * Everything is put back after resume: awake, the PMIC is as mainline has it.
 * Not done: VLDO28 enable (stock sets it; off on mainline), Vcore/VSRAM sleep
 * voltages, pwrap command slots.
 */
struct pmic_prep {
	u16 reg, mask, val;
	u8 step;
	bool md_off_only;
	u16 copy_from;		/* take the value from this register instead */
};

static const struct pmic_prep pmic_prep[] = {
	{ 0x0470, BIT(1), BIT(1), 1 },		/* buck low-Iq mode */
	{ 0x0008, BIT(15), BIT(15), 1 },	/* power-good force */
	{ 0x000c, BIT(9), BIT(9), 1 },
	/* LDO CON0: ON_CTRL sw, MODE_CTRL hw, SRCLK_MODE_SEL srclken0 */
	{ 0x0a16, 0x00ec, 0x0004, 1 },		/* VUSB33 */
	{ 0x0a34, 0x00ec, 0x0004, 1 },		/* VIO28 */
	{ 0x0a4c, 0x00ec, 0x0004, 1 },		/* VIO18 */
	{ 0x0a00, 0x00ec, 0x0004, 1 },		/* VA18 */
	{ 0x0a6e, 0xffff, 0x020e, 1 },		/* VA10: on/off by SRCLKEN */
	{ 0x0282, BIT(3), 0, 1, true },		/* AUXADC clock hardware enable off */
	{ 0x024c, BIT(2), BIT(2), 1, true },	/* efuse clock power-down */
	{ 0x0676, BIT(8), BIT(8), 2 },		/* VS1 VSLEEP_EN */
	{ 0x068a, BIT(8), BIT(8), 2 },		/* VS2 VSLEEP_EN */
	{ 0x060a, 0x007f, 0, 4, false, 0x0608 },	/* Vcore VOSEL_ON = VOSEL */
	{ 0x060c, 0x007f, 0x0010, 4 },		/* Vcore VOSEL_SLEEP 0.7 V */
	{ 0x044a, 0x0300, 0, 4 },		/* RG_VCORE_VSLEEP_SEL for 0.7 V */
	{ 0x0612, BIT(8), BIT(8), 4 },		/* Vcore VSLEEP_EN */
	{ 0x0600, BIT(1), BIT(1), 4 },		/* Vcore VOSEL_CTRL: by SRCLKEN */
	/*
	 * The PMIC's own sleep state while SRCLKEN_IN0 is low. In it the PMIC
	 * raises no interrupt (no RTC alarm, no power key) unless its "audio
	 * SMPS" clock is kept from gating itself: found by elimination on the
	 * phone, 2026-11-24; costs about 1 mA.
	 */
	{ 0x0282, BIT(1), 0, 8 },
	/* VTCXO24 (26 MHz buffer) on and off with SRCLKEN_IN0, as stock: 3.5 mA */
	{ 0x0a04, 0x3808, 0x0008, 8 },
	{ 0x0204, 0x0010, 0x0010, 8 },
	/* last: from here on the PMIC follows SRCLKEN_IN0/IN1 and the oscillator select */
	{ 0x0204, 0x0070, 0x0070, 1 },
};

static uint pmic;
module_param(pmic, uint, 0644);
static struct regmap *pmic_map;

/*
 * 26 MHz off the way stock does it. The firmware has two ways to deal with the
 * PMIC wrapper when the clock goes: put it to sleep through a handshake (flag
 * bit 17 set, "no SCP"), or leave it running from the low-power oscillator the
 * SCP keeps (bit 17 clear, what every shipped phone does). The first works
 * once per boot: after one real clock stop the wrapper never acknowledges a
 * sleep request again. So we
 * provide what the SCP provides, with the SCP core left in reset:
 * - ULPOSC on through the SCP clock block and trimmed to about 250 MHz;
 * - the wrapper's clock divider for it (/16) and, before every suspend, the
 *   wrapper's clock mux on ULPOSC (the firmware only sets the mux itself when
 *   it may power down infra, and that variant does not wake);
 * - RG_SLP_RW_EN in the PMIC: its interface stays usable in sleep.
 * The SCP clock block answers only with its infra gate open; closed, a read
 * hangs the bus. With the mux on a stopped ULPOSC the wrapper has no clock.
 */
#define SCPCLK_BASE		0x100a4000
#define  SCPCLK_ENABLE		0x04	/* sys, ULPOSC enable, ULPOSC output */
#define  SCPCLK_SAFE_ACK	0x08
#define  SCPCLK_PMICW_CTRL	0x34
#define   PMICW_CLK_ULPOSC	BIT(8)
#define INFRA_SW_CG0_CLR	0x084
#define  INFRA_CG0_SCP		BIT(4)
#define INFRA_PMICW_CLK		0x098
#define  INFRA_PMICW_DIV16	BIT(8)
#define INFRA_RG_OSC_CON	0xb00
#define  RG_OSC_CON_BASE	0x00000219
#define  RG_OSC_CALI		GENMASK(29, 24)
#define TOPCK_MISC_CFG_0	0x104
#define TOPCK_DBG_CFG		0x10c
#define TOPCK_CLK26CALI_0	0x220
#define TOPCK_CLK26CALI_1	0x224
#define ABIST_ULPOSC		3
#define ULPOSC_KHZ		250000
#define PMIC_RG_SPI_CON		0x2f0	/* bit 0: RG_SLP_RW_EN */

static bool ulposc = true;
module_param(ulposc, bool, 0444);
static void __iomem *scpclk;
static bool ulposc_ok;

/* The frequency meter on one of the "abist" inputs, as the vendor kernel drives it */
static int spm_abist_khz(unsigned int id)
{
	u32 dbg = readl(topck + TOPCK_DBG_CFG), misc = readl(topck + TOPCK_MISC_CFG_0);
	u32 cali = readl(topck + TOPCK_CLK26CALI_0), v;
	int i;

	writel((dbg & 0xffc0fffc) | id << 16, topck + TOPCK_DBG_CFG);
	writel((misc & 0x00ffffff) | 0x01000000, topck + TOPCK_MISC_CFG_0);
	writel(0x1000, topck + TOPCK_CLK26CALI_0);
	writel(0x1010, topck + TOPCK_CLK26CALI_0);
	for (i = 0; i < 10000 && (readl(topck + TOPCK_CLK26CALI_0) & 0x10); i++)
		udelay(10);
	v = readl(topck + TOPCK_CLK26CALI_1) & 0xffff;
	writel(dbg, topck + TOPCK_DBG_CFG);
	writel(misc, topck + TOPCK_MISC_CFG_0);
	writel(cali & ~0x10, topck + TOPCK_CLK26CALI_0);

	return i < 10000 ? v * 26000 / 1024 * 2 : -ETIMEDOUT;
}

static int spm_ulposc_trim(unsigned int cal)
{
	writel(RG_OSC_CON_BASE | FIELD_PREP(RG_OSC_CALI, cal), infracfg + INFRA_RG_OSC_CON);
	usleep_range(200, 300);
	return spm_abist_khz(ABIST_ULPOSC);
}

static void spm_ulposc_setup(void)
{
	unsigned int lo = 0, hi = 0x3f, cal;
	int khz;

	if (!ulposc || !pmic_map)
		return;
	scpclk = ioremap(SCPCLK_BASE, 0x100);
	if (!scpclk)
		return;

	writel(INFRA_CG0_SCP, infracfg + INFRA_SW_CG0_CLR);
	udelay(100);
	writel(RG_OSC_CON_BASE | FIELD_PREP(RG_OSC_CALI, 0x2c), infracfg + INFRA_RG_OSC_CON);
	writel(readl(scpclk + SCPCLK_ENABLE) | 7, scpclk + SCPCLK_ENABLE);
	usleep_range(2000, 3000);
	spm_abist_khz(ABIST_ULPOSC);		/* the first reading after the start is off */

	/* The frequency rises with the trim value */
	while (hi - lo > 1) {
		cal = (lo + hi) / 2;
		khz = spm_ulposc_trim(cal);
		if (khz < 0)
			break;
		if (khz > ULPOSC_KHZ)
			hi = cal;
		else
			lo = cal;
	}
	khz = spm_ulposc_trim(lo);
	cal = lo;
	if (khz >= 0 && abs(spm_ulposc_trim(hi) - ULPOSC_KHZ) < abs(khz - ULPOSC_KHZ))
		cal = hi;
	khz = spm_ulposc_trim(cal);
	if (khz < ULPOSC_KHZ * 9 / 10 || khz > ULPOSC_KHZ * 11 / 10 ||
	    !(readl(scpclk + SCPCLK_SAFE_ACK) & BIT(1))) {
		pr_warn("spm4: ULPOSC not usable (%d kHz, trim %#x, ack %#x): 26 MHz stays on\n",
			khz, cal, readl(scpclk + SCPCLK_SAFE_ACK));
		return;
	}

	writel(readl(infracfg + INFRA_PMICW_CLK) | INFRA_PMICW_DIV16, infracfg + INFRA_PMICW_CLK);
	if (regmap_update_bits(pmic_map, PMIC_RG_SPI_CON, BIT(0), BIT(0))) {
		pr_warn("spm4: RG_SLP_RW_EN not set: 26 MHz stays on\n");
		return;
	}
	ulposc_ok = true;
	/* 26 MHz may go, and the PMIC's voltage steps for it */
	md_src_req = 0x11;
	if (!pmic)
		pmic = 14;
	pr_info("spm4: ULPOSC %d kHz (trim %#x), wrapper clock /16: 26 MHz-off sleep enabled\n",
		khz, cal);
}

/* Before the firmware starts: the wrapper keeps a clock when 26 MHz stops */
static void spm_pwrap_clock(bool sleep)
{
	if (!ulposc_ok)
		return;
	writel(INFRA_CG0_SCP, infracfg + INFRA_SW_CG0_CLR);
	writel(sleep ? PMICW_CLK_ULPOSC : 0, scpclk + SCPCLK_PMICW_CTRL);
}

static unsigned int pmic_saved[ARRAY_SIZE(pmic_prep)];
static bool pmic_applied[ARRAY_SIZE(pmic_prep)];

static bool spm_md_conn_off(void)
{
	return (readl(spm + MD1_PWR_CON) & 0x1f) == 0x12 &&
	       (readl(spm + C2K_PWR_CON) & 0x1f) == 0x12 &&
	       (readl(spm + CONN_PWR_CON) & 0x1f) == 0x12;
}

static int spm_pm_notify(struct notifier_block *nb, unsigned long event, void *unused)
{
	int i;

	if (event == PM_SUSPEND_PREPARE && armed && pmic && pmic_map) {
		bool off = spm_md_conn_off();

		for (i = 0; i < ARRAY_SIZE(pmic_prep); i++) {
			const struct pmic_prep *e = &pmic_prep[i];

			if (!(pmic & e->step) || (e->md_off_only && !off))
				continue;
			unsigned int val = e->val;

			if (e->copy_from && regmap_read(pmic_map, e->copy_from, &val))
				continue;
			if (regmap_read(pmic_map, e->reg, &pmic_saved[i]) ||
			    regmap_update_bits(pmic_map, e->reg, e->mask, val)) {
				pr_err("spm4: PMIC %#x failed\n", e->reg);
				continue;
			}
			pmic_applied[i] = true;
		}
	} else if (event == PM_POST_SUSPEND) {
		for (i = ARRAY_SIZE(pmic_prep) - 1; i >= 0; i--) {
			if (!pmic_applied[i])
				continue;
			regmap_update_bits(pmic_map, pmic_prep[i].reg, pmic_prep[i].mask,
					   pmic_saved[i]);
			pmic_applied[i] = false;
		}
	}
	return NOTIFY_OK;
}

static struct notifier_block spm_pm_nb = { .notifier_call = spm_pm_notify };

static void spm_pwrap_slots(bool apply)
{
	unsigned int v;
	int i;

	if (apply) {
		if (!pmic_map || regmap_read(pmic_map, PMIC_VCORE_ANA_CON7, &v))
			return;
		for (i = 0; i < 16; i++) {
			saved_slots[i][0] = readl(pwrap + PWRAP_DVFS_ADR(i));
			saved_slots[i][1] = readl(pwrap + PWRAP_DVFS_WDATA(i));
			/* every slot harmless: rewrite the register as it is */
			writel(PMIC_VCORE_ANA_CON7, pwrap + PWRAP_DVFS_ADR(i));
			writel(v & ~PMIC_LOW_IQ, pwrap + PWRAP_DVFS_WDATA(i));
		}
		writel(v | PMIC_LOW_IQ, pwrap + PWRAP_DVFS_WDATA(12));
		slots_set = true;
		pr_info("spm4: pwrap slots: VCORE_ANA_CON7 %#x, slot 12 = %#x, others %#x (were %#x/%#x)\n",
			v, (u32)(v | PMIC_LOW_IQ), (u32)(v & ~PMIC_LOW_IQ), saved_slots[12][0],
			saved_slots[12][1]);
	} else if (slots_set) {
		for (i = 0; i < 16; i++) {
			writel(saved_slots[i][0], pwrap + PWRAP_DVFS_ADR(i));
			writel(saved_slots[i][1], pwrap + PWRAP_DVFS_WDATA(i));
		}
	}
}

static void spm_find_pmic(void)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "mediatek,mt6797-pwrap");
	struct platform_device *pw = np ? of_find_device_by_node(np) : NULL;

	of_node_put(np);
	if (pw)
		pmic_map = dev_get_regmap(&pw->dev, NULL);
	pr_info("spm4: PMIC regmap %sfound\n", pmic_map ? "" : "not ");
}

static irqreturn_t spm_isr(int irq, void *data)
{
	/* Normally cleaned before interrupts come back on; make sure it ends */
	writel(readl(spm + SPM_IRQ_MASK) | ISRM_RET_IRQ_AUX | BIT(3), spm + SPM_IRQ_MASK);
	writel(ISRS_PCM_RETURN, spm + SPM_IRQ_STA);
	writel(0x3ff, spm + SPM_SW_INT_CLEAR);
	return IRQ_HANDLED;
}

static int spm_suspend_enter(void)
{
	u32 saved[ARRAY_SIZE(saved_offs)], gic[GIC_SPI_REGS], sta[18];
	u32 v, con0, con1, val0, val1, cg[3] = { 0, 0, 0 }, fl, timer, g[4];
	int i, ret;

	/*
	 * Only with the CPU powered off through the ATF, as stock does: with a
	 * plain WFI the first cycle of a boot ended in the firmware's watchdog.
	 */
	if (!armed || !cpu_pdn || readl(spm + PCM_PWR_IO_EN) ||
	    (readl(spm + PCM_CON1) & PCM_WDT_EN)) {
		spm_wfi();
		return 0;
	}

	/* As the stock kernel: this flag exactly when modem, C2K and connectivity are all off */
	fl = flags & ~SPM_FLAG_DIS_MD_INFRA_PDN;
	if (md_flag && spm_md_conn_off())
		fl |= SPM_FLAG_DIS_MD_INFRA_PDN;

	writel((readl(infracfg + INFRA_MISC) & ~INFRA_MD_SRC_REQ) | (md_src_req & 0xff) << 24,
	       infracfg + INFRA_MISC);

	for (i = 0; i < ARRAY_SIZE(saved_offs); i++)
		saved[i] = readl(spm + saved_offs[i]);
	val0 = readl(spm + SPM_POWER_ON_VAL0);
	if (!val0 && val0_first) {
		val0 = val0_first;
		writel(val0, spm + SPM_POWER_ON_VAL0);
	}
	val1 = readl(spm + SPM_POWER_ON_VAL1);

	ret = spm_reset_pcm();
	if (ret) {
		pr_err("spm4: PCM reset failed\n");
		spm_wfi();
		return 0;
	}
	writel(SPM_KEY | PCM_CK_EN | EN_IM_SLEEP_DVS, spm + PCM_CON0);
	writel(SPM_KEY | EVENT_LOCK_EN | SRAM_ISOINT_B | SRAM_SLEEP_B | IM_NONRP_EN |
	       MIF_APBEN | SCP_APB_INTERNAL_EN, spm + PCM_CON1);
	writel(1, spm + SPM_SW_INT_CLEAR);

	writel(lower_32_bits(im_dma), spm + PCM_IM_PTR);
	writel(im_words - 1, spm + PCM_IM_LEN);
	con0 = readl(spm + PCM_CON0) & ~(IM_KICK_L | PCM_KICK_L);
	writel(con0 | SPM_KEY | PCM_CK_EN | IM_KICK_L, spm + PCM_CON0);
	writel(con0 | SPM_KEY | PCM_CK_EN, spm + PCM_CON0);
	mdelay(2);

	writel(val0, spm + PCM_REG_DATA_INI);
	writel(PCM_RF_SYNC_R0, spm + PCM_PWR_IO_EN);
	writel(0, spm + PCM_PWR_IO_EN);
	writel(val1, spm + PCM_REG_DATA_INI);
	writel(PCM_RF_SYNC_R7, spm + PCM_PWR_IO_EN);
	writel(0, spm + PCM_PWR_IO_EN);
	for (i = 0; i < 16; i++)
		writel(vec[i], spm + PCM_EVENT_VECTOR(i));

	writel(SUSPEND_AP_STANDBY_CON | (readl(spm + SPM_AP_STANDBY_CON) & BIT(23)),
	       spm + SPM_AP_STANDBY_CON);
	writel(src_req, spm + SPM_SRC_REQ);
	writel(SUSPEND_SRC_MASK, spm + SPM_SRC_MASK);
	writel(SUSPEND_SRC2_MASK, spm + SPM_SRC2_MASK);
	writel(readl(spm + SPM_CLK_CON) | CC_SRCLKENA_MASK_0, spm + SPM_CLK_CON);
	for (i = 0; i < 10; i++)
		writel(1, spm + MPx_CPUy_WFI_EN(i));

	/* sysclk settle, as the vendor computes it */
	writel(readl(spm + SPM_CLK_CON) | SYS_SETTLE_SEL, spm + SPM_CLK_CON);
	writel(0, spm + SPM_CLK_SETTLE);
	v = readl(spm + SPM_CLK_SETTLE);
	writel(SPM_SYSCLK_SETTLE - v, spm + SPM_CLK_SETTLE);

	timer = timer_s && timer_s < PCM_TIMER_MAX / 32768 ? timer_s * 32768 : PCM_TIMER_MAX;
	writel(timer, spm + PCM_TIMER_VAL);
	writel(readl(spm + PCM_CON1) | SPM_KEY | PCM_TIMER_EN, spm + PCM_CON1);
	writel(~(u32)(SUSPEND_WAKE_SRC | 1), spm + SPM_WAKEUP_EVENT_MASK);
	writel((readl(spm + SPM_IRQ_MASK) & ISRM_TWAM) | ISRM_RET_IRQ_AUX,
	       spm + SPM_IRQ_MASK);
	/*
	 * The PCM watchdog, always: with the CPU off it is the only way out of a
	 * cycle that does not wake (TOPRGU turns it into a reset).
	 */
	writel(timer + wdt_s * 32768, spm + PCM_WDT_VAL);
	con1 = readl(spm + PCM_CON1) & ~PCM_WDT_WAKE_MODE;
	writel(con1 | SPM_KEY | PCM_WDT_EN, spm + PCM_CON1);

	if (infra_ungate) {
		for (i = 0; i < 3; i++) {
			cg[i] = readl(infracfg + infra_cg[i][2]);
			writel(0xffffffff, infracfg + infra_cg[i][1]);
		}
	}

	if (mask_gic) {
		for (i = 1; i < GIC_SPI_REGS; i++) {
			gic[i] = readl(gicd + GICD_ISENABLER(i));
			writel(0xffffffff, gicd + GICD_ICENABLER(i));
		}
		writel(BIT((SPM_SPI + 32) % 32),
		       gicd + GICD_ISENABLER((SPM_SPI + 32) / 32));
	}

	writel(0xffffffff, spm + SPM_MAS_PAUSE_MASK_B);
	writel(0xffffffff, spm + SPM_MAS_PAUSE2_MASK_B);
	writel(0, spm + PCM_REG_DATA_INI);
	writel(fl, spm + SPM_SW_FLAG);
	writel(0, spm + SPM_SW_RSV_0);
	writel(readl(spm + SPM_CLK_CON) | SPM_LOCK_INFRA_DCM, spm + SPM_CLK_CON);
	spm_pwrap_clock(true);
	writel(io_en & (PCM_PWRIO_EN_R0 | PCM_PWRIO_EN_R7), spm + PCM_PWR_IO_EN);
	con0 = readl(spm + PCM_CON0) & ~(IM_KICK_L | PCM_KICK_L);
	writel(con0 | SPM_KEY | PCM_CK_EN | PCM_KICK_L, spm + PCM_CON0);
	writel(con0 | SPM_KEY | PCM_CK_EN, spm + PCM_CON0);

	MARK("0 kicked");
	sta[13] = mt6797_sleep_cpu_suspend(cpu_pdn);
	MARK("2 back from the firmware");
	/* How the SPM interrupt looks at the GIC right after the wake */
	g[0] = readl(gicd + 0x200 + 4 * ((SPM_SPI + 32) / 32));	/* ISPENDR */
	g[1] = readl(gicd + GICD_ISENABLER((SPM_SPI + 32) / 32));
	g[2] = readl(spm + SPM_IRQ_MASK);
	g[3] = readl(spm + SPM_IRQ_STA);

	if (infra_ungate)
		for (i = 0; i < 3; i++)
			writel(cg[i], infracfg + infra_cg[i][0]);

	MARK("3 back");
	sta[0] = readl(spm + PCM_REG_DATA_INI);		/* assert PC if non-zero */
	sta[1] = readl(spm + SPM_SW_RSV_0);		/* r12 */
	sta[2] = readl(spm + SPM_WAKEUP_STA);
	sta[3] = readl(spm + SPM_BSI_D0_SR);		/* wake_misc */
	sta[4] = readl(spm + SPM_BSI_D1_SR);		/* timer_out */
	sta[5] = readl(spm + PCM_REG_DATA(13));
	sta[6] = readl(spm + SPM_SW_DEBUG);
	sta[7] = readl(spm + SPM_BSI_D2_SR);		/* event_reg */
	sta[8] = readl(spm + SPM_IRQ_STA);
	sta[9] = readl(spm + PCM_FSM_STA);
	sta[10] = readl(spm + PCM_REG_DATA(0));
	sta[11] = readl(spm + PCM_REG_DATA(7));
	sta[12] = readl(spm + PCM_REG_DATA(15));
	/*
	 * Only in a dry run. After a real cycle one of these four reads hangs
	 * the CPU (hardware watchdog reset 31 s after the wake; boots 101-104),
	 * which one is not known.
	 */
	sta[14] = sta[15] = sta[16] = sta[17] = 0;
	if (!io_en) {
		sta[14] = readl(spm + PCM_REG_DATA(6));
		sta[15] = readl(spm + PCM_REG_DATA(12));
		sta[16] = readl(spm + SPM_WAKEUP_MISC);
		sta[17] = readl(spm + SPM_DVFS_CON);
	}

	MARK("4 status read");
	/* PCM watchdog off first, then what the vendor cleans after a wake */
	writel(SPM_KEY | (readl(spm + PCM_CON1) & 0xffff & ~(PCM_WDT_EN | PCM_TIMER_EN)),
	       spm + PCM_CON1);
	writel(0, spm + SPM_CPU_WAKEUP_EVENT);
	writel(0xffffffff, spm + SPM_WAKEUP_EVENT_MASK);
	writel(readl(spm + SPM_IRQ_MASK) | ISRM_RET_IRQ_AUX | BIT(3), spm + SPM_IRQ_MASK);
	writel(ISRS_PCM_RETURN, spm + SPM_IRQ_STA);
	writel(0x3ff, spm + SPM_SW_INT_CLEAR);

	/*
	 * Hand the outputs back to POWER_ON_VAL0/1. If the firmware left other
	 * values in r0/r7, keep what drives the hardware right now.
	 */
	if (readl(spm + PCM_PWR_IO_EN)) {
		if (sta[10] != val0)
			writel(sta[10], spm + SPM_POWER_ON_VAL0);
		if (copy_val1 && sta[11] != val1)
			writel(sta[11], spm + SPM_POWER_ON_VAL1);
		/*
		 * Normally not r7 -> POWER_ON_VAL1: after a real 26 MHz-off cycle r7
		 * has PCM_CK_SEL0 (bit 4) clear, and with that as the next
		 * start value the firmware's pwrap sleep handshake gets no
		 * acknowledge (assert_pc 0x355, safe abort; boot 105).
		 */
		writel(0, spm + PCM_PWR_IO_EN);
	}
	MARK("5 disconnected");
	spm_pwrap_clock(false);
	ret = spm_reset_pcm();
	MARK("6 pcm reset");
	for (i = 0; i < ARRAY_SIZE(saved_offs); i++) {
		if (saved_offs[i] == PCM_CON1)
			writel(SPM_KEY | (saved[i] & 0xffff), spm + PCM_CON1);
		else
			writel(saved[i], spm + saved_offs[i]);
	}
	if (mask_gic)
		for (i = 1; i < GIC_SPI_REGS; i++)
			writel(gic[i], gicd + GICD_ISENABLER(i));

	pr_info("spm4: io_en %#x flags %#x src_req %#x timer %u s gic %d: assert_pc %#x r12 %#x raw %#x misc %#x timer_out %u r13 %#x debug %#x event %#x isr %#x fsm %#x\n",
		io_en, fl, src_req, timer_s, mask_gic, sta[0], sta[1], sta[2], sta[3], sta[4],
		sta[5], sta[6], sta[7], sta[8], sta[9]);
	pr_info("spm4: at wake GIC pend %#x en %#x (SPM bit %lu), SPM_IRQ_MASK %#x IRQ_STA %#x\n",
		g[0], g[1], BIT((SPM_SPI + 32) % 32), g[2], g[3]);
	pr_info("spm4: at wake r6 %#x r12 %#x wakeup_misc %#x dvfs_con %#x\n",
		sta[14], sta[15], sta[16], sta[17]);
	pr_info("spm4: at wake r0 %#x r7 %#x r15 %#x axi0/psci %#x cg %#x/%#x/%#x dvfs_con %#x; val0 %#x->%#x val1 %#x->%#x; reset %d fsm %#x\n",
		sta[10], sta[11], sta[12], sta[13], cg[0], cg[1], cg[2], readl(spm + 0x400), val0, readl(spm + SPM_POWER_ON_VAL0),
		val1, readl(spm + SPM_POWER_ON_VAL1), ret, readl(spm + PCM_FSM_STA));
	return 0;
}

static int __init spm_suspend_init(void)
{
	struct of_phandle_args args = { .args_count = 3,
		.args = { GIC_SPI, SPM_SPI, IRQ_TYPE_LEVEL_LOW } };
	const struct firmware *fw;
	int ret;

	pdev = platform_device_register_simple("nikel-spm-suspend", -1, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	ret = dma_coerce_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
	if (ret)
		goto err_dev;
	ret = firmware_request_nowarn(&fw, fw_name, &pdev->dev);
	if (ret)	/* Android keeps all firmware in one directory */
		ret = request_firmware(&fw, kbasename(fw_name), &pdev->dev);
	if (ret)
		goto err_dev;
	im_words = fw->size >= 2 ? fw->data[0] | fw->data[1] << 8 : 0;
	if (!im_words || im_words > 2048 || fw->size < 2 + im_words * 4 + 72) {
		ret = -EINVAL;
		release_firmware(fw);
		goto err_dev;
	}
	im_bytes = PAGE_ALIGN(im_words * 4);
	im = dma_alloc_coherent(&pdev->dev, im_bytes, &im_dma, GFP_KERNEL);
	if (!im) {
		ret = -ENOMEM;
		release_firmware(fw);
		goto err_dev;
	}
	memcpy(im, fw->data + 2, im_words * 4);
	memcpy(vec, fw->data + 2 + im_words * 4 + 8, sizeof(vec));
	pr_info("spm4: %s \"%s\", %u words at %pad\n", fw_name,
		fw->data + 2 + im_words * 4 + 72, im_words, &im_dma);
	release_firmware(fw);

	spm = ioremap(SPM_BASE, 0x1000);
	gicd = ioremap(GICD_BASE, 0x1000);
	mcucfg = ioremap(MCUCFG_BASE, 0x3000);
	apmixed = ioremap(APMIXED_BASE, 0x1000);
	topck = ioremap(TOPCKGEN_BASE, 0x1000);
	infracfg = ioremap(INFRACFG_BASE, 0x2000);
	pwrap = ioremap(PWRAP_BASE, 0x1000);
	ret = -ENOMEM;
	if (!spm || !gicd || !mcucfg || !apmixed || !topck || !infracfg || !pwrap)
		goto err_map;

	ret = spm_dram_info();
	if (ret) {
		pr_err("spm4: no DRAM information (%d)\n", ret);
		goto err_map;
	}

	/* PCM clock select as the bootloader leaves it (see spm_suspend_enter) */
	if ((readl(spm + SPM_POWER_ON_VAL1) & 0x30) != 0x30) {
		pr_info("spm4: POWER_ON_VAL1 %#x: PCM_CK_SEL0/1 set again (bootloader: 0x15830)\n",
			readl(spm + SPM_POWER_ON_VAL1));
		writel(readl(spm + SPM_POWER_ON_VAL1) | 0x30, spm + SPM_POWER_ON_VAL1);
	}

	/* Quiet the SPM interrupt before it gets a handler */
	writel(readl(spm + SPM_IRQ_MASK) | ISRM_RET_IRQ_AUX | BIT(3) | ISRM_TWAM,
	       spm + SPM_IRQ_MASK);
	writel(0xffffffff, spm + SPM_IRQ_STA);
	writel(0x3ff, spm + SPM_SW_INT_CLEAR);

	args.np = of_find_compatible_node(NULL, NULL, "mediatek,mt6797-sysirq");
	if (!args.np) {
		ret = -ENODEV;
		goto err_map;
	}
	spm_irq = irq_create_of_mapping(&args);
	of_node_put(args.np);
	if (!spm_irq) {
		ret = -EINVAL;
		goto err_map;
	}
	ret = request_irq(spm_irq, spm_isr, IRQF_NO_SUSPEND, "nikel-spm", pdev);
	if (ret)
		goto err_map;

	spm_pll_sleep_ctl(true);
	spm_find_pmic();
	spm_ulposc_setup();
	if (slots)
		spm_pwrap_slots(true);
	register_pm_notifier(&spm_pm_nb);
	WRITE_ONCE(mt6797_sleep_enter_hook, spm_suspend_enter);
	pr_info("spm4: hook installed, irq %d, armed %d\n", spm_irq, armed);
	return 0;

err_map:
	if (spm)
		iounmap(spm);
	if (gicd)
		iounmap(gicd);
	if (mcucfg)
		iounmap(mcucfg);
	if (apmixed)
		iounmap(apmixed);
	if (topck)
		iounmap(topck);
	if (infracfg)
		iounmap(infracfg);
	if (pwrap)
		iounmap(pwrap);
	dma_free_coherent(&pdev->dev, im_bytes, im, im_dma);
err_dev:
	platform_device_unregister(pdev);
	return ret;
}

static void __exit spm_suspend_exit(void)
{
	WRITE_ONCE(mt6797_sleep_enter_hook, NULL);
	unregister_pm_notifier(&spm_pm_nb);
	spm_pwrap_slots(false);
	spm_pll_sleep_ctl(false);
	free_irq(spm_irq, pdev);
	if (scpclk)
		iounmap(scpclk);
	iounmap(apmixed);
	iounmap(topck);
	iounmap(infracfg);
	iounmap(pwrap);
	iounmap(spm);
	iounmap(gicd);
	iounmap(mcucfg);
	dma_free_coherent(&pdev->dev, im_bytes, im, im_dma);
	platform_device_unregister(pdev);
}

module_init(spm_suspend_init);
module_exit(spm_suspend_exit);
MODULE_DESCRIPTION("MT6797 suspend with the SPM firmware (test)");
MODULE_LICENSE("GPL");
