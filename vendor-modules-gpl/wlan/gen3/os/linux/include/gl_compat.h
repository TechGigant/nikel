/* SPDX-License-Identifier: GPL-2.0 */
/*
 * nikel: compatibility shims for building the MediaTek gen3 WLAN driver
 * (written for Linux 3.18) against mainline Linux 7.x. Our own file, not part
 * of the vendor release.
 *
 * Force-included into every translation unit by the Makefile, i.e. before any
 * driver header. Only kernel API adaptation lives here; no driver logic.
 */
#ifndef _GL_COMPAT_H
#define _GL_COMPAT_H

#include <linux/version.h>
#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/string.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/debug.h>
#include <linux/sched/clock.h>
#include <uapi/linux/sched/types.h>
#include <linux/uaccess.h>
#include <linux/io.h>
#include <linux/timer.h>
#include <linux/ktime.h>
#include <linux/timekeeping.h>
#include <linux/semaphore.h>
#include <linux/interrupt.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/skbuff.h>
#include <linux/dma-mapping.h>
#include <linux/pm_wakeup.h>
#include <linux/jiffies.h>
#include <linux/ieee80211.h>
#include <net/cfg80211.h>

/* ---- cfg80211: enum ieee80211_band became enum nl80211_band (v4.7) ---- */
#define ieee80211_band			nl80211_band
#define IEEE80211_BAND_2GHZ		NL80211_BAND_2GHZ
#define IEEE80211_BAND_5GHZ		NL80211_BAND_5GHZ
#define IEEE80211_BAND_60GHZ		NL80211_BAND_60GHZ
#define IEEE80211_NUM_BANDS		NUM_NL80211_BANDS

/* cfg80211_scan_done() takes a struct cfg80211_scan_info since v4.8 */
static inline void kalCfg80211ScanDone(struct cfg80211_scan_request *request, bool aborted)
{
	struct cfg80211_scan_info info = {
		.aborted = aborted,
	};

	cfg80211_scan_done(request, &info);
}

/* ---- timers: del_timer*() were renamed to timer_delete*() ---- */
#ifndef del_timer_sync
#define del_timer_sync(_t)		timer_delete_sync(_t)
#endif
#ifndef del_timer
#define del_timer(_t)			timer_delete(_t)
#endif

/* ---- strings ---- */
#define strnicmp(_a, _b, _n)		strncasecmp(_a, _b, _n)

/*
 * strncpy() is gone from the kernel. The driver relies on its exact semantics
 * (no forced termination, zero padding up to n), so provide them.
 */
static inline char *kal_compat_strncpy(char *dest, const char *src, size_t n)
{
	size_t i;

	for (i = 0; i < n && src[i] != '\0'; i++)
		dest[i] = src[i];
	for (; i < n; i++)
		dest[i] = '\0';
	return dest;
}
#undef strncpy
#define strncpy(_d, _s, _n)		kal_compat_strncpy((char *)(_d), (const char *)(_s), _n)

/*
 * ---- show_stack() is not exported to modules (and grew a log level) ----
 * Accepts the old two-argument and the new three-argument form.
 */
static inline void kal_compat_show_stack(struct task_struct *task)
{
	if (task)
		sched_show_task(task);
	else
		dump_stack();
}
#define show_stack(_task, ...)		kal_compat_show_stack(_task)

/* ---- networking ---- */
/* netif_rx() is safe from any context since v5.18; netif_rx_ni() is gone */
#define netif_rx_ni(_skb)		netif_rx(_skb)

/* ---- I/O ---- */
#define ioremap_nocache(_addr, _size)	ioremap(_addr, _size)

/*
 * ---- Android wake locks -> wakeup sources ----
 * Only used when the driver is built with CONFIG_ANDROID=1 (GEN3_WAKE_LOCK=1
 * in the Makefile); otherwise its KAL_WAKE_LOCK*() macros are empty.
 */
#define WAKE_LOCK_SUSPEND		0

/* tested with "#if" before os/linux/include/gl_os.h supplies this default */
#ifndef CONFIG_ANDROID
#define CONFIG_ANDROID			0
#endif

struct wake_lock {
	struct wakeup_source *ws;
};

static inline void wake_lock_init(struct wake_lock *lock, int type, const char *name)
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

static inline void wake_lock_timeout(struct wake_lock *lock, long timeout)
{
	if (lock->ws)
		__pm_wakeup_event(lock->ws, jiffies_to_msecs(timeout));
}

static inline void wake_unlock(struct wake_lock *lock)
{
	if (lock->ws)
		__pm_relax(lock->ws);
}

static inline int wake_lock_active(struct wake_lock *lock)
{
	return lock->ws ? lock->ws->active : 0;
}

/* Runtime switch, defined in os/linux/gl_init.c; see nic/nic_rx.c */
extern int nikel_keep_awake;
/* -1: as cfg80211 asks; 0 CAM, 1 max PSP, 2 fast PSP when power save is switched on */
extern int nikel_ps_mode;
/* 0: errors and warnings only, no firmware log; 1: the vendor's chatty default */
extern int nikel_verbose;
/* Latency probe: timestamped marks, read back from the nikel_ts parameter */
void nikel_ts(char id);

#endif /* _GL_COMPAT_H */
