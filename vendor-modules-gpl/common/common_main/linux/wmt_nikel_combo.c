// SPDX-License-Identifier: GPL-2.0
/*
 * nikel: the common_main generation serves external combo chips (MT6620/28/30/32
 * on SDIO or UART) and the SoC-integrated consys from one code base and picks
 * the path at run time through wmt_detect_get_chip_type(). This phone only has
 * the SoC consys (MT6797) behind BTIF, so the combo files (wmt_ic_66xx.c,
 * hif_sdio.c, stp_sdio.c, stp_uart.c, stp_dbg_combo.c, mtk_wcn_cmb_hw.c,
 * common_detect/wmt_detect*.c, sdio_detect.c, wmt_gpio.c) are not built.
 *
 * This file holds what the shared code still references from them: the chip
 * type (always SoC) and "not there" answers for the combo branches, none of
 * which can be reached with that chip type.
 */

#ifdef DFT_TAG
#undef DFT_TAG
#endif
#define DFT_TAG         "[WMT-NIKEL]"

#include "osal_typedef.h"
#include "osal.h"
#include "wmt_detect.h"
#include "wmt_gpio.h"
#include "wmt_exp.h"
#include "hif_sdio.h"
#include "stp_sdio.h"
#include "stp_dbg_combo.h"
#include "mtk_wcn_cmb_hw.h"

/* common_detect/wmt_detect.c */
ENUM_WMT_CHIP_TYPE wmt_detect_get_chip_type(void)
{
	return WMT_CHIP_TYPE_SOC;
}

/* common_detect/wmt_gpio.c: no combo pin is described, nothing to control */
GPIO_CTRL_INFO gpio_ctrl_info = {
	.gpio_ctrl_state = {
		[0 ... GPIO_PIN_ID_MAX - 1] = { .gpio_num = (INT32)DEFAULT_PIN_ID },
	},
};

/* platform/mtk_wcn_cmb_hw.c */
INT32 mtk_wcn_cmb_hw_init(P_PWR_SEQ_TIME pPwrSeqTime)
{
	return -1;
}

INT32 mtk_wcn_cmb_hw_deinit(VOID)
{
	return 0;
}

INT32 mtk_wcn_cmb_hw_pwr_on(VOID)
{
	return -1;
}

INT32 mtk_wcn_cmb_hw_pwr_off(VOID)
{
	return -1;
}

INT32 mtk_wcn_cmb_hw_rst(VOID)
{
	return -1;
}

INT32 mtk_wcn_cmb_hw_state_show(VOID)
{
	return -1;
}

/* linux/hif_sdio.c */
INT32 mtk_wcn_hif_sdio_wmt_control(WMT_SDIO_FUNC_TYPE func_type, MTK_WCN_BOOL is_on)
{
	return -1;
}

INT32 mtk_wcn_hif_sdio_update_cb_reg(INT32(*ts_update)(VOID))
{
	return -1;
}

/* linux/stp_sdio.c */
MTK_WCN_STP_SDIO_HIF_INFO g_stp_sdio_host_info;

INT32 stp_sdio_rw_retry(ENUM_STP_SDIO_HIF_TYPE_T type, UINT32 retry_limit,
		MTK_WCN_HIF_SDIO_CLTCTX clt_ctx, UINT32 offset, PUINT32 pData, UINT32 len)
{
	return -1;
}

VOID stp_sdio_dump_register(VOID)
{
}

#if STP_SDIO_DBG_SUPPORT && (STP_SDIO_TXDBG || STP_SDIO_TXPERFDBG)
VOID stp_sdio_txdbg_dump(VOID)
{
}
#endif

/* linux/stp_dbg_combo.c */
INT32 stp_dbg_combo_core_dump(INT32 dump_sink)
{
	return -1;
}

PUINT8 stp_dbg_combo_id_to_task(UINT32 id)
{
	return (PUINT8)"<combo n/a>";
}
