// SPDX-License-Identifier: GPL-2.0
/*
 * nikel: glue that makes the MediaTek WMT/STP common driver
 * ("common_main" generation) self-sufficient on a mainline system without the
 * Android userspace helpers.
 *
 *  - module init/exit: what wmt_loader did through /dev/wmtdetect
 *    (COMBO_IOCTL_SET_CHIP_ID + COMBO_IOCTL_DO_MODULE_INIT), i.e. the chip id
 *    is fixed to 0x6797 and the sub-drivers are initialised in the order of
 *    common_detect/drv_init/conn_drv_init.c (which is not built, nor is
 *    wmt_detect.c: there is no /dev/wmtdetect);
 *  - launcher replacement: what wmt_launcher did through /dev/stpwmt
 *    (WMT_IOCTL_SET_STP_MODE and the answer to the "srh_patch" request with
 *    WMT_IOCTL_SET_PATCH_NUM / WMT_IOCTL_SET_PATCH_INFO);
 *  - /sys/kernel/debug/mtk_wmt/func_ctrl to switch functions from a shell.
 */

#ifdef DFT_TAG
#undef DFT_TAG
#endif
#define DFT_TAG         "[WMT-NIKEL]"

#include <linux/debugfs.h>
#include <linux/firmware.h>
#include <linux/seq_file.h>

#include "osal_typedef.h"
#include "osal.h"
#include "wmt_dev.h"
#include "wmt_core.h"
#include "wmt_exp.h"
#include "wmt_lib.h"
#include "stp_core.h"
#include "stp_exp.h"
#include <mtk_wcn_cmb_stub.h>

/* sub-driver entry points (vendor: common_detect/drv_init/inc/) */
extern INT32 mtk_wcn_common_drv_init(VOID);
extern VOID mtk_wcn_common_drv_exit(VOID);
extern int mtk_wcn_stpbt_drv_init(void);
extern void mtk_wcn_stpbt_drv_exit(void);
#ifdef WMT_NIKEL_HAVE_GPS
extern int mtk_wcn_stpgps_drv_init(void);
extern void mtk_wcn_stpgps_drv_exit(void);
#endif
extern INT32 mtk_wcn_wmt_wifi_init(VOID);
extern VOID mtk_wcn_wmt_wifi_exit(VOID);

/* wmt_dev.c */
extern struct device *wmt_dev;
extern P_WMT_PATCH_INFO pPatchInfo;
extern UINT32 pAtchNum;

/*
 * Set by the WLAN driver (gl_rst.c) when it wants a whole-chip reset, polled
 * by wmt_chrdev_wifi.c. In the vendor kernel both were built in; as modules
 * the WLAN driver depends on this one, so the variable has to live here.
 */
UINT32 g_IsNeedDoChipReset;
EXPORT_SYMBOL(g_IsNeedDoChipReset);

/* ------------------------------------------------------------------------
 * device for request_firmware()
 * ------------------------------------------------------------------------
 */
static struct device *wmt_nikel_pdev;

void wmt_nikel_set_fw_device(struct device *dev)
{
	wmt_nikel_pdev = dev;
}

struct device *wmt_nikel_fw_device(void)
{
	/* the consys platform device once bound, else the stpwmt class device */
	if (wmt_nikel_pdev)
		return wmt_nikel_pdev;
	return IS_ERR_OR_NULL(wmt_dev) ? NULL : wmt_dev;
}

/* ------------------------------------------------------------------------
 * wmt_launcher replacement: patch search
 *
 * The launcher scanned the firmware directory for the ROM patch files of the
 * chip, read the 28 byte header (WMT_PATCH) of each and reported, through
 * WMT_IOCTL_SET_PATCH_NUM / WMT_IOCTL_SET_PATCH_INFO:
 *   - the number of patches:   high nibble of header byte 24
 *   - the download sequence:   low nibble of header byte 24
 *   - the 4 address bytes:     header bytes 24..27 with byte 24 cleared
 *   - the file name
 * Here the two MT6797 patch names are fixed and the same information is
 * derived from the headers.
 * ------------------------------------------------------------------------
 */
static const char * const wmt_nikel_patch_names[WMT_NIKEL_PATCH_NUM] = {
	WMT_NIKEL_PATCH_NAME_0,
	WMT_NIKEL_PATCH_NAME_1,
};

#define WMT_NIKEL_PATCH_INFO_OFFSET	24	/* offsetof(WMT_PATCH, u4PatchVer) */

int wmt_nikel_patch_search(void)
{
	P_WMT_PATCH_INFO info;
	UINT32 i;
	int ret;

	info = kcalloc(WMT_NIKEL_PATCH_NUM, sizeof(WMT_PATCH_INFO), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	for (i = 0; i < WMT_NIKEL_PATCH_NUM; i++) {
		const char *name = wmt_nikel_patch_names[i];
		const struct firmware *fw = NULL;
		const UINT8 *hdr;
		UINT32 num, seq;

		ret = request_firmware(&fw, name, wmt_nikel_fw_device());
		if (ret) {
			WMT_ERR_FUNC("request_firmware(%s) failed(%d)\n", name, ret);
			goto err;
		}
		if (fw->size <= sizeof(WMT_PATCH)) {
			WMT_ERR_FUNC("patch %s too small(%zu)\n", name, fw->size);
			release_firmware(fw);
			ret = -EINVAL;
			goto err;
		}
		hdr = fw->data + WMT_NIKEL_PATCH_INFO_OFFSET;
		num = (hdr[0] & 0xF0) >> 4;
		seq = hdr[0] & 0x0F;
		WMT_INFO_FUNC("patch %s: num %u, seq %u, addr 0x00,0x%02x,0x%02x,0x%02x, hw 0x%02x%02x, sw 0x%02x%02x\n",
			      name, num, seq, hdr[1], hdr[2], hdr[3],
			      fw->data[20], fw->data[21], fw->data[22], fw->data[23]);
		if (num != WMT_NIKEL_PATCH_NUM || seq < 1 || seq > WMT_NIKEL_PATCH_NUM ||
		    info[seq - 1].dowloadSeq != 0) {
			WMT_ERR_FUNC("patch %s: unexpected num/seq (%u/%u)\n", name, num, seq);
			release_firmware(fw);
			ret = -EINVAL;
			goto err;
		}
		info[seq - 1].dowloadSeq = seq;
		info[seq - 1].addRess[0] = 0x00;
		info[seq - 1].addRess[1] = hdr[1];
		info[seq - 1].addRess[2] = hdr[2];
		info[seq - 1].addRess[3] = hdr[3];
		strscpy(info[seq - 1].patchName, name, sizeof(info[seq - 1].patchName));
		release_firmware(fw);
	}

	/* same bookkeeping as WMT_IOCTL_SET_PATCH_NUM / WMT_IOCTL_SET_PATCH_INFO */
	kfree(pPatchInfo);
	pPatchInfo = info;
	pAtchNum = WMT_NIKEL_PATCH_NUM;
	wmt_lib_set_patch_num(pAtchNum);
	wmt_lib_set_patch_info(pPatchInfo);
	return 0;

err:
	kfree(info);
	return ret;
}

/* ------------------------------------------------------------------------
 * wmt_launcher replacement: WMT_IOCTL_SET_STP_MODE
 *
 * The launcher passed (baud << 8) | (fm mode << 4) | stp mode; for the SoC
 * consys that is STP_BTIF_FULL with the FM "comm" interface (WMT_FM_COMM).
 * The code mirrors the ioctl handler in wmt_dev.c.
 * ------------------------------------------------------------------------
 */
int wmt_nikel_launcher_init(void)
{
	unsigned long hifconf = (WMT_FM_COMM << 4) | STP_BTIF_FULL;
	P_OSAL_OP pOp;
	P_OSAL_SIGNAL pSignal;
	P_WMT_HIF_CONF pHif;
	MTK_WCN_BOOL bRet;
	INT32 iRet;

	/* WMT_IOCTL_SET_LAUNCHER_KILL(0) */
	wmt_lib_set_stp_wmt_last_close(0);

	iRet = wmt_lib_set_hif(hifconf);
	if (iRet) {
		WMT_ERR_FUNC("wmt_lib_set_hif fail(%d)\n", iRet);
		return -EINVAL;
	}

	pOp = wmt_lib_get_free_op();
	if (!pOp) {
		WMT_ERR_FUNC("get_free_lxop fail\n");
		return -ENOMEM;
	}
	pSignal = &pOp->signal;
	pOp->op.opId = WMT_OPID_HIF_CONF;

	pHif = wmt_lib_get_hif();

	osal_memcpy(&pOp->op.au4OpData[0], pHif, sizeof(WMT_HIF_CONF));
	pOp->op.u4InfoBit = WMT_OP_HIF_BIT;
	pSignal->timeoutValue = 0;

	bRet = wmt_lib_put_act_op(pOp);
	WMT_INFO_FUNC("WMT_OPID_HIF_CONF result(%d)\n", bRet);
	return (bRet == MTK_WCN_BOOL_FALSE) ? -EIO : 0;
}

/* ------------------------------------------------------------------------
 * debugfs: /sys/kernel/debug/mtk_wmt/func_ctrl
 *   echo "bt on"   > func_ctrl      echo "bt off"   > func_ctrl
 *   echo "wifi on" > func_ctrl      echo "wifi off" > func_ctrl
 *   echo "pwr on"  > func_ctrl      echo "pwr off"  > func_ctrl
 * also: fm, gps, lpbk, ant. "pwr" is the loopback function, which powers the
 * consys up (ROM patch download included) without any radio function.
 * ------------------------------------------------------------------------
 */
static struct dentry *wmt_nikel_dbg_dir;
static DEFINE_MUTEX(wmt_nikel_func_lock);
static int wmt_nikel_last_result = -1;

static const struct {
	const char *name;
	ENUM_WMTDRV_TYPE_T type;
} wmt_nikel_funcs[] = {
	{ "bt", WMTDRV_TYPE_BT },
	{ "fm", WMTDRV_TYPE_FM },
	{ "gps", WMTDRV_TYPE_GPS },
	{ "wifi", WMTDRV_TYPE_WIFI },
	{ "lpbk", WMTDRV_TYPE_LPBK },
	{ "pwr", WMTDRV_TYPE_LPBK },
#ifdef CONFIG_MTK_COMBO_ANT
	{ "ant", WMTDRV_TYPE_ANT },
#endif
};

static ssize_t wmt_nikel_func_ctrl_write(struct file *file, const char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	char buf[32];
	char func[8], op[8];
	MTK_WCN_BOOL bRet;
	size_t i;
	int on;

	if (count == 0 || count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	if (sscanf(buf, "%7s %7s", func, op) != 2)
		return -EINVAL;
	if (!strcmp(op, "on") || !strcmp(op, "1"))
		on = 1;
	else if (!strcmp(op, "off") || !strcmp(op, "0"))
		on = 0;
	else
		return -EINVAL;

	for (i = 0; i < ARRAY_SIZE(wmt_nikel_funcs); i++)
		if (!strcmp(func, wmt_nikel_funcs[i].name))
			break;
	if (i == ARRAY_SIZE(wmt_nikel_funcs))
		return -EINVAL;

	if (mutex_lock_interruptible(&wmt_nikel_func_lock))
		return -ERESTARTSYS;
	WMT_INFO_FUNC("func_ctrl: %s %s\n", func, on ? "on" : "off");
	if (on)
		bRet = mtk_wcn_wmt_func_on(wmt_nikel_funcs[i].type);
	else
		bRet = mtk_wcn_wmt_func_off(wmt_nikel_funcs[i].type);
	wmt_nikel_last_result = (bRet == MTK_WCN_BOOL_FALSE) ? 0 : 1;
	WMT_INFO_FUNC("func_ctrl: %s %s -> %s\n", func, on ? "on" : "off",
		      wmt_nikel_last_result ? "ok" : "FAIL");
	mutex_unlock(&wmt_nikel_func_lock);

	return wmt_nikel_last_result ? count : -EIO;
}

static int wmt_nikel_func_ctrl_show(struct seq_file *s, void *unused)
{
	seq_puts(s, "usage: echo \"<bt|fm|gps|wifi|lpbk|pwr"
#ifdef CONFIG_MTK_COMBO_ANT
		 "|ant"
#endif
		 "> <on|off>\" > func_ctrl\n");
	seq_printf(s, "last result: %s\n",
		   wmt_nikel_last_result < 0 ? "none" :
		   wmt_nikel_last_result ? "ok" : "fail");
	seq_printf(s, "chip id: 0x%x\n", mtk_wcn_wmt_chipid_query());
	return 0;
}

static int wmt_nikel_func_ctrl_open(struct inode *inode, struct file *file)
{
	return single_open(file, wmt_nikel_func_ctrl_show, inode->i_private);
}

static const struct file_operations wmt_nikel_func_ctrl_fops = {
	.owner = THIS_MODULE,
	.open = wmt_nikel_func_ctrl_open,
	.read = seq_read,
	.write = wmt_nikel_func_ctrl_write,
	.llseek = seq_lseek,
	.release = single_release,
};

int wmt_nikel_debugfs_init(void)
{
	wmt_nikel_dbg_dir = debugfs_create_dir("mtk_wmt", NULL);
	debugfs_create_file("func_ctrl", 0600, wmt_nikel_dbg_dir, NULL,
			    &wmt_nikel_func_ctrl_fops);
	return 0;
}

void wmt_nikel_debugfs_exit(void)
{
	debugfs_remove_recursive(wmt_nikel_dbg_dir);
	wmt_nikel_dbg_dir = NULL;
}

/* ------------------------------------------------------------------------
 * module init/exit (wmt_loader replacement)
 * ------------------------------------------------------------------------
 */
static bool wmt_nikel_bt_ok;
static bool __maybe_unused wmt_nikel_gps_ok;
static bool wmt_nikel_wifi_ok;

static int __init wmt_nikel_init(void)
{
	int ret;

	/* COMBO_IOCTL_SET_CHIP_ID: SoC consys, no external combo chip to detect */
	mtk_wcn_wmt_set_chipid(WMT_NIKEL_SOC_CHIPID);

	/* COMBO_IOCTL_DO_MODULE_INIT: do_connectivity_driver_init() order */
	ret = mtk_wcn_common_drv_init();
	if (ret) {
		WMT_ERR_FUNC("WMT common driver init failed(%d)\n", ret);
		return -ENODEV;
	}

	ret = mtk_wcn_stpbt_drv_init();
	if (ret)
		WMT_ERR_FUNC("BT char device init failed(%d)\n", ret);
	wmt_nikel_bt_ok = !ret;

#ifdef WMT_NIKEL_HAVE_GPS
	ret = mtk_wcn_stpgps_drv_init();
	if (ret)
		WMT_ERR_FUNC("GPS char device init failed(%d)\n", ret);
	wmt_nikel_gps_ok = !ret;
#endif

	ret = mtk_wcn_wmt_wifi_init();
	if (ret)
		WMT_ERR_FUNC("WMT-WIFI char device init failed(%d)\n", ret);
	wmt_nikel_wifi_ok = !ret;

	/* wmt_launcher start-up: STP/FM mode */
	ret = wmt_nikel_launcher_init();
	if (ret)
		WMT_ERR_FUNC("HIF configuration failed(%d), func on will not work\n", ret);

	wmt_nikel_debugfs_init();
	return 0;
}

static void __exit wmt_nikel_exit(void)
{
	wmt_nikel_debugfs_exit();
	if (wmt_nikel_wifi_ok)
		mtk_wcn_wmt_wifi_exit();
#ifdef WMT_NIKEL_HAVE_GPS
	if (wmt_nikel_gps_ok)
		mtk_wcn_stpgps_drv_exit();
#endif
	if (wmt_nikel_bt_ok)
		mtk_wcn_stpbt_drv_exit();
	mtk_wcn_common_drv_exit();
}

module_init(wmt_nikel_init);
module_exit(wmt_nikel_exit);

MODULE_FIRMWARE("WMT_SOC.cfg");
MODULE_FIRMWARE(WMT_NIKEL_PATCH_NAME_0);
MODULE_FIRMWARE(WMT_NIKEL_PATCH_NAME_1);
MODULE_DESCRIPTION("MediaTek WMT/STP common driver for MT6797 (mainline port)");
