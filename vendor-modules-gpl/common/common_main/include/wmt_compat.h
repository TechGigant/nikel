/* SPDX-License-Identifier: GPL-2.0 */
/*
 * nikel: compatibility shims for building the MediaTek 3.18
 * WMT/STP common driver ("common_main" generation) against mainline Linux (7.4).
 *
 * This header is force-included (-include) into every object of mtk_wmt.ko,
 * see ../../Kbuild. It holds every replacement for a kernel API that changed
 * since 3.18 and for the MediaTek/Android platform headers that do not exist
 * in mainline (mt-plat, mach, aee, emi_mpu, upmu, wakelock, ...).
 */
#ifndef _WMT_COMPAT_H_
#define _WMT_COMPAT_H_

/*
 * CONFIG_PM_WAKELOCKS (userspace wake locks, set in the Android kernel because SystemSuspend
 * uses /sys/power/wake_lock) selects the vendor's 3.18 wakeup_source_init() path, which no
 * longer exists. The ported path is the wake_lock shim below, whatever the kernel's setting.
 * No kernel header tests the symbol.
 */
#undef CONFIG_PM_WAKELOCKS

#include <linux/version.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/types.h>
#include <linux/string.h>
#include <linux/io.h>
#include <linux/uaccess.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/debug.h>
#include <linux/sched/clock.h>
#include <linux/timekeeping.h>
#include <linux/time64.h>
#include <linux/rtc.h>
#include <linux/timer.h>
#include <linux/device.h>
#include <linux/proc_fs.h>
#include <linux/pm_wakeup.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/sizes.h>
#include <linux/vmalloc.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/semaphore.h>
#include <linux/of.h>

/* ------------------------------------------------------------------------
 * Small API renames
 * ------------------------------------------------------------------------
 */
#define ioremap_nocache(addr, size)	ioremap(addr, size)

/* strncpy() was removed from the kernel; the driver relies on its exact
 * semantics (zero padding, no forced termination) in a few places. */
static inline char *wmt_compat_strncpy(char *dst, const char *src, size_t n)
{
	size_t i;

	for (i = 0; i < n && src[i] != '\0'; i++)
		dst[i] = src[i];
	for (; i < n; i++)
		dst[i] = '\0';
	return dst;
}
#define strncpy(dst, src, n)		wmt_compat_strncpy(dst, src, n)
#define strlcpy(dst, src, size)		strscpy(dst, src, size)
#define PDE_DATA(inode)			pde_data(inode)

/* class_create() lost its owner argument in 6.4 */
static inline struct class *wmt_compat_class_create(const char *name)
{
	return class_create(name);
}
#define class_create(owner, name)	wmt_compat_class_create(name)

/*
 * A module that contains trace_printk() makes the kernel allocate the
 * trace_printk buffers and print its "DEBUG kernel" banner when it is loaded.
 * The two users (osal_ftrace_print(), the BT character device's ftrace_print();
 * both off unless switched on through a debug command) log through pr_debug().
 */
#undef trace_printk
#define trace_printk(fmt, ...)		pr_debug(fmt, ##__VA_ARGS__)

/* MediaTek "mt_io.h"/"sync_write.h": write followed by a barrier */
#define mt_reg_sync_writel(v, a) \
	do { \
		writel((v), (void __iomem *)(a)); \
		mb(); \
	} while (0)

/* ------------------------------------------------------------------------
 * Time: struct timeval, do_gettimeofday(), rtc_time_to_tm()
 * ------------------------------------------------------------------------
 */
struct timeval {
	long tv_sec;
	long tv_usec;
};

static inline void do_gettimeofday(struct timeval *tv)
{
	struct timespec64 ts;

	ktime_get_real_ts64(&ts);
	tv->tv_sec = ts.tv_sec;
	tv->tv_usec = ts.tv_nsec / NSEC_PER_USEC;
}

#define rtc_time_to_tm(time, tm)	rtc_time64_to_tm((time64_t)(time), (tm))

/* ------------------------------------------------------------------------
 * Android wake_lock -> wakeup source
 * ------------------------------------------------------------------------
 */
#define WAKE_LOCK_SUSPEND	0

struct wake_lock {
	struct wakeup_source *ws;
};

static inline void wake_lock_init(struct wake_lock *lock, int type,
				  const char *name)
{
	lock->ws = wakeup_source_register(NULL, name);
}

static inline void wake_lock_destroy(struct wake_lock *lock)
{
	wakeup_source_unregister(lock->ws);
	lock->ws = NULL;
}

static inline void wake_lock(struct wake_lock *lock)
{
	if (lock->ws)
		__pm_stay_awake(lock->ws);
}

static inline void wake_unlock(struct wake_lock *lock)
{
	if (lock->ws)
		__pm_relax(lock->ws);
}

/* timeout in jiffies, as Android's wake_lock_timeout() */
static inline void wake_lock_timeout(struct wake_lock *lock, long timeout)
{
	if (lock->ws)
		__pm_wakeup_event(lock->ws, jiffies_to_msecs(timeout));
}

static inline int wake_lock_active(struct wake_lock *lock)
{
	return lock->ws ? lock->ws->active : 0;
}

/* ------------------------------------------------------------------------
 * AEE (Android exception engine): no equivalent, log only
 * ------------------------------------------------------------------------
 */
#define DB_OPT_DEFAULT			0
#define DB_OPT_WCN_ISSUE_INFO		0
#define DB_OPT_FTRACE			0

#define aee_kernel_warning_api(file, line, db_opt, module, msg...) \
	pr_warn("[WMT-AEE] %s:%d %s\n", file, line, module)
#define aee_kernel_exception_api(file, line, db_opt, module, msg...) \
	pr_err("[WMT-AEE] %s:%d %s\n", file, line, module)
#define aee_kernel_dal_show(msg)	pr_warn("[WMT-AEE] %s", msg)
/* coredump hand-over to the Android exception daemon: dropped, log only */
#define aed_combo_exception(log, log_size, phy, phy_size, detail) \
	pr_warn("[WMT-AEE] combo exception: %s (dump of %d bytes dropped)\n", \
		(const char *)(detail), (int)(phy_size))
#define aed_combo_exception_api(log, log_size, phy, phy_size, detail, db_opt) \
	aed_combo_exception(log, log_size, phy, phy_size, detail)

/* ------------------------------------------------------------------------
 * <mtk_rtc.h>: the 32 kHz RTC clock output for an external combo chip. Only
 * reached from the combo power sequence (mtk_wcn_cmb_hw.c), which is not
 * built; the SoC consys does not use it.
 * ------------------------------------------------------------------------
 */
#define RTC_GPIO_USER_GPS		0
#define rtc_gpio_enable_32k(user)	do { } while (0)

/* ------------------------------------------------------------------------
 * EMI MPU: mainline has no EMI MPU driver. HARDWARE STUB: the shared EMI
 * region is NOT protected against stray access by the connectivity MCU or
 * other bus masters; the vendor call is reduced to a warning.
 * ------------------------------------------------------------------------
 */
#define NO_PROTECTION	0
#define SEC_RW		1
#define SEC_RW_NSEC_R	2
#define SEC_RW_NSEC_W	3
#define SEC_R_NSEC_R	4
#define FORBIDDEN	5
#define SEC_R_NSEC_RW	6

#define SET_ACCESS_PERMISSON(d7, d6, d5, d4, d3, d2, d1, d0) \
	((((unsigned int)(d7)) << 21) | (((unsigned int)(d6)) << 18) | \
	 (((unsigned int)(d5)) << 15) | (((unsigned int)(d4)) << 12) | \
	 (((unsigned int)(d3)) << 9) | (((unsigned int)(d2)) << 6) | \
	 (((unsigned int)(d1)) << 3) | ((unsigned int)(d0)))

static inline int emi_mpu_set_region_protection(unsigned long long start,
						unsigned long long end,
						int region,
						unsigned int access_permission)
{
	pr_warn("[WMT-COMPAT] EMI MPU not available: region %d [0x%llx-0x%llx] apc 0x%x NOT applied\n",
		region, start, end, access_permission);
	return 0;
}

/* ------------------------------------------------------------------------
 * PMIC (MT6351) register field access used next to the regulator API.
 * Only RG_VCN28_ON_CTRL (LDO_VCN28_CON0 0x0A0C bit 3, "HW control mode")
 * is touched by the non-legacy path. It is written through the regmap of
 * the vcn28 regulator, i.e. the PMIC wrapper regmap.
 * ------------------------------------------------------------------------
 */
#define MT6351_PMIC_RG_VCN28_ON_CTRL		1
#define WMT_MT6351_LDO_VCN28_CON0		0x0A0C
#define WMT_MT6351_RG_VCN28_ON_CTRL_MASK	0x1
#define WMT_MT6351_RG_VCN28_ON_CTRL_SHIFT	3

static inline int wmt_compat_pmic_set(struct regulator *reg, unsigned int id,
				      unsigned int val)
{
	struct regmap *map;
	int ret;

	if (id != MT6351_PMIC_RG_VCN28_ON_CTRL)
		return -EINVAL;
	if (IS_ERR_OR_NULL(reg))
		return -ENODEV;
	map = regulator_get_regmap(reg);
	if (IS_ERR(map)) {
		pr_warn("[WMT-COMPAT] no PMIC regmap for RG_VCN28_ON_CTRL=%u (%ld)\n",
			val, PTR_ERR(map));
		return PTR_ERR(map);
	}
	ret = regmap_update_bits(map, WMT_MT6351_LDO_VCN28_CON0,
				 WMT_MT6351_RG_VCN28_ON_CTRL_MASK <<
				 WMT_MT6351_RG_VCN28_ON_CTRL_SHIFT,
				 (val & WMT_MT6351_RG_VCN28_ON_CTRL_MASK) <<
				 WMT_MT6351_RG_VCN28_ON_CTRL_SHIFT);
	if (ret)
		pr_warn("[WMT-COMPAT] RG_VCN28_ON_CTRL=%u failed (%d)\n", val, ret);
	return ret;
}

/* ------------------------------------------------------------------------
 * TOPRGU software reset register (vendor mtk_wdt_swsysret_config()):
 * WDT_SWSYSRST (+0x18), unlock key 0x88000000, same read-modify-write as the
 * vendor watchdog driver. The base is the consys node's second reg entry.
 * ------------------------------------------------------------------------
 */
#define WMT_COMPAT_WDT_SWSYSRST		0x18
#define WMT_COMPAT_WDT_SWSYS_RST_KEY	0x88000000

static inline int wmt_compat_wdt_swsysret_config(void __iomem *rgu_base,
						 int bit, int set_value)
{
	unsigned int val;

	if (!rgu_base)
		return -ENODEV;
	val = readl(rgu_base + WMT_COMPAT_WDT_SWSYSRST);
	val |= WMT_COMPAT_WDT_SWSYS_RST_KEY;
	if (set_value == 1)
		val |= bit;
	if (set_value == 0)
		val &= ~bit;
	writel(val, rgu_base + WMT_COMPAT_WDT_SWSYSRST);
	mb();
	return 0;
}

/* ------------------------------------------------------------------------
 * Firmware loading (replaces filp_open/vfs_read + the wmt_launcher daemon)
 * ------------------------------------------------------------------------
 */
#define WMT_NIKEL_SOC_CHIPID		0x6797
#define WMT_NIKEL_PATCH_NUM		2
#define WMT_NIKEL_PATCH_NAME_0		"ROMv3_patch_1_0_hdr.bin"
#define WMT_NIKEL_PATCH_NAME_1		"ROMv3_patch_1_1_hdr.bin"

struct device;
/* device used for request_firmware(); set by the consys platform probe */
struct device *wmt_nikel_fw_device(void);
void wmt_nikel_set_fw_device(struct device *dev);
/* launcher replacement: fill patch number/info from the patch headers */
int wmt_nikel_patch_search(void);
/* launcher replacement: STP mode (BTIF full) + FM mode, WMT_OPID_HIF_CONF */
int wmt_nikel_launcher_init(void);
/* debugfs: /sys/kernel/debug/mtk_wmt/func_ctrl */
int wmt_nikel_debugfs_init(void);
void wmt_nikel_debugfs_exit(void);

#endif /* _WMT_COMPAT_H_ */
