/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Compatibility layer for building the MediaTek 3.18 BTIF driver against a
 * mainline kernel.  Everything that replaces a removed vendor/Android header
 * or a removed kernel API lives here; it is force-included from Kbuild.
 */
#ifndef __BTIF_COMPAT_H_
#define __BTIF_COMPAT_H_

#include <linux/types.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/timekeeping.h>
#include <linux/time64.h>
#include <asm/barrier.h>

/*
 * The vendor Kconfig options that select the non-mainline code paths must be
 * off: legacy clock manager, non-DT resources.
 */
#ifdef CONFIG_MTK_CLKMGR
#error "the legacy mt_clkmgr path is not supported, use the common clock framework"
#endif
#ifndef CONFIG_OF
#error "the BTIF driver needs CONFIG_OF"
#endif

/* ---- <mt_io.h> ---------------------------------------------------------- */
#ifndef IOMEM
#define IOMEM(a)	((void __force __iomem *)((a)))
#endif

/* ---- <sync_write.h>: verbatim copies of the vendor macros --------------- */
#define mt_reg_sync_writel(v, a) \
	do {    \
		__raw_writel((v), (void __force __iomem *)((a)));   \
		mb();  \
	} while (0)

#define mt_reg_sync_writew(v, a) \
	do {    \
		__raw_writew((v), (void __force __iomem *)((a)));   \
		mb();  \
	} while (0)

#define mt_reg_sync_writeb(v, a) \
	do {    \
		__raw_writeb((v), (void __force __iomem *)((a)));   \
		mb();  \
	} while (0)

/* ---- <mt_lpae.h> --------------------------------------------------------
 * CONFIG_MTK_LM_MODE was not set in the vendor nikel configuration, so
 * enable_4G() was the constant-0 inline there as well.
 */
static inline unsigned int enable_4G(void)
{
	return 0;
}

/* ---- struct timeval / do_gettimeofday() (removed in v5.x) --------------- */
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

#endif /* __BTIF_COMPAT_H_ */
