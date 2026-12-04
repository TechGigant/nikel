/*
* Copyright (C) 2016 MediaTek Inc.
*
* This program is free software: you can redistribute it and/or modify it under the terms of the
* GNU General Public License version 2 as published by the Free Software Foundation.
*
* This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
* without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
* See the GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License along with this program.
* If not, see <http://www.gnu.org/licenses/>.
*/

#include <linux/threads.h>
#include <linux/printk.h>
#include <linux/cpumask.h>
#include "gl_typedef.h"

/*
 * nikel: the vendor implementation asked the MediaTek PPM governor
 * (mt_ppm_sysboost_core/_freq, BOOST_BY_WIFI) for more cores / 2 GHz while
 * throughput is high. There is no PPM in mainline; cpufreq (schedutil) does
 * the job. Kept as a no-op so that the callers stay untouched.
 */
INT_32 kalBoostCpu(UINT_32 core_num)
{
	pr_debug("kalBoostCpu, core_num:%d (no-op on mainline)\n", core_num);
	return 0;
}
