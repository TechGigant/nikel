# SPDX-License-Identifier: GPL-2.0
#
# MediaTek "gen3" WLAN driver (CONSYS MT6797, AHB "sdioLike" HIF), out-of-tree build
# against mainline. nikel: rewritten from the Makefile of the SHIFT release (commit in
# ../../ORIGIN) with its selections for CONFIG_MTK_COMBO_CHIP="CONSYS_6797", a user
# build, no AEE, no Passpoint, no MET. Station mode only; optional features are
# switched off in include/config.h and in the object list below.
#
#   make -C <linux> O=<build> ARCH=arm64 LLVM=1 M=$PWD modules

WMT_DIR ?= $(src)/../../common

# Symbols of the WMT/STP module (mtk_wmt.ko) this driver links against
WMT_SYMVERS ?= $(WMT_DIR)/Module.symvers
KBUILD_EXTRA_SYMBOLS += $(wildcard $(WMT_SYMVERS))

# --- as the SHIFT Makefile for CONSYS_6797 ---
ccflags-y += -UMT6620 -UMT6628 -UMT5931 -UMT6630
ccflags-y += -DLINUX -DMT6797
ccflags-y += -DCFG_SUPPORT_DEBUG_FS=0
ccflags-y += -DCFG_SUPPORT_TSF_USING_BOOTTIME=1
ccflags-y += -DARP_MONITER_ENABLE=1
ccflags-y += -DCFG_SUPPORT_CHNL_CONFLICT_REVISE=1
ccflags-y += -DCFG_SUPPORT_AEE=0
ccflags-y += -DBUILD_QA_DBG=0
ccflags-y += -DCFG_SUPPORT_PASSPOINT=0 -DCFG_HS20_DEBUG=0 -DCFG_ENABLE_GTK_FRAME_FILTER=0
ccflags-y += -DDBG=0
ccflags-y += -DFW_CFG_SUPPORT
# set by the vendor's connectivity Makefile for CONSYS_6797
ccflags-y += -DCFG_SPM_WORKAROUND_FOR_HOTSPOT=0

# --- differs from the SHIFT Makefile ---
# no A-GPS assistance through nl80211 testmode, no MET tracing, no procfs
# debug files (-DWLAN_INCLUDE_PROC dropped, gl_proc.o not built)
ccflags-y += -DCFG_SUPPORT_AGPS_ASSIST=0
ccflags-y += -DCFG_MET_PACKET_TRACE_SUPPORT=0

ccflags-y += -I$(src)/os -I$(src)/os/linux/include -I$(src)/os/linux/hif/ahb_sdioLike/include
ccflags-y += -I$(src)/include -I$(src)/include/nic -I$(src)/include/mgmt
ccflags-y += -I$(WMT_DIR)/common_main/include -I$(WMT_DIR)/common_detect

# every translation unit sees the mainline compatibility shims first
ccflags-y += -include $(src)/os/linux/include/gl_compat.h

# All driver messages go through pr_debug()/pr_info() (DBGLOG, include/debug.h)
# and are filtered at run time by the driver's own per-module masks
# (aucDebugModule[], "D<n>" written to /dev/wmtWifi). -DDEBUG makes the
# pr_debug() sites enabled by default with CONFIG_DYNAMIC_DEBUG.
# Build with GEN3_LOG=0 to leave them to dynamic debug alone.
GEN3_LOG ?= 1
ifeq ($(GEN3_LOG),1)
ccflags-y += -DDEBUG
endif

# Android wake locks as wakeup sources (gl_compat.h). 0: the KAL_WAKE_LOCK*()
# macros are empty, as in every build for a kernel without CONFIG_ANDROID.
GEN3_WAKE_LOCK ?= 0
ifeq ($(GEN3_WAKE_LOCK),1)
ccflags-y += -DCONFIG_ANDROID=1
endif

# noise classes of this code base: locals left behind by switched-off
# features / DBG=0, functions without a header prototype, vendor formatting,
# empty ASSERT()/debug macros after if
ccflags-y += -Wno-unused-variable -Wno-unused-but-set-variable
ccflags-y += -Wno-missing-prototypes -Wno-missing-declarations
ccflags-y += -Wno-misleading-indentation -Wno-empty-body
# deliberate (commented) fall-throughs of the vendor code; "if ((a == b))"
ccflags-y += -Wno-implicit-fallthrough -Wno-parentheses-equality

# extra flags for audits, e.g. GEN3_EXTRA_CFLAGS="-Wpointer-to-int-cast -Wint-to-pointer-cast"
ccflags-y += $(GEN3_EXTRA_CFLAGS)

MODULE_NAME := wlan_gen3
obj-m += $(MODULE_NAME).o

COMMON_DIR  := common/
OS_DIR      := os/linux/
NIC_DIR     := nic/
MGMT_DIR    := mgmt/
HIF_DIR     := os/linux/hif/ahb_sdioLike/
PLAT_DIR    := os/linux/plat/mt6797/

COMMON_OBJS := $(COMMON_DIR)dump.o \
	$(COMMON_DIR)wlan_lib.o \
	$(COMMON_DIR)wlan_oid.o \
	$(COMMON_DIR)debug.o \
	$(COMMON_DIR)fwcfg.o

NIC_OBJS := $(NIC_DIR)nic.o \
	$(NIC_DIR)nic_tx.o \
	$(NIC_DIR)nic_rx.o \
	$(NIC_DIR)nic_pwr_mgt.o \
	$(NIC_DIR)nic_rate.o \
	$(NIC_DIR)cmd_buf.o \
	$(NIC_DIR)que_mgt.o \
	$(NIC_DIR)nic_cmd_event.o

OS_OBJS := $(OS_DIR)gl_init.o \
	$(OS_DIR)gl_kal.o \
	$(OS_DIR)gl_rst.o \
	$(OS_DIR)gl_cfg80211.o \
	$(OS_DIR)platform.o

MGMT_OBJS := $(MGMT_DIR)ais_fsm.o \
	$(MGMT_DIR)aaa_fsm.o \
	$(MGMT_DIR)assoc.o \
	$(MGMT_DIR)auth.o \
	$(MGMT_DIR)bss.o \
	$(MGMT_DIR)cnm.o \
	$(MGMT_DIR)cnm_timer.o \
	$(MGMT_DIR)cnm_mem.o \
	$(MGMT_DIR)hem_mbox.o \
	$(MGMT_DIR)mib.o \
	$(MGMT_DIR)privacy.o \
	$(MGMT_DIR)rate.o \
	$(MGMT_DIR)rlm.o \
	$(MGMT_DIR)rlm_domain.o \
	$(MGMT_DIR)rlm_obss.o \
	$(MGMT_DIR)rlm_protection.o \
	$(MGMT_DIR)rsn.o \
	$(MGMT_DIR)saa_fsm.o \
	$(MGMT_DIR)scan.o \
	$(MGMT_DIR)scan_fsm.o \
	$(MGMT_DIR)swcr.o \
	$(MGMT_DIR)roaming_fsm.o \
	$(MGMT_DIR)tkip_mic.o \
	$(MGMT_DIR)stats.o

HIF_OBJS := $(HIF_DIR)arm.o \
	$(HIF_DIR)ahb.o \
	$(HIF_DIR)ahb_pdma.o \
	$(HIF_DIR)sdio_bus_driver.o

PLAT_OBJS := $(PLAT_DIR)plat_priv.o

# Objects of the SHIFT Makefile that are not built (features switched off for
# the mainline port, sources kept in the tree): wext (gl_wext.o gl_wext_priv.o),
# BoW (wlan_bow.o gl_bow.o), P2P (wlan_p2p.o p2p_nic.o gl_p2p*.o mgmt/p2p_*.o),
# WAPI (wapi.o), TDLS (tdls.o), Passpoint (hs20.o), Android vendor commands
# (gl_vendor.o), procfs debug (gl_proc.o).

$(MODULE_NAME)-objs := $(COMMON_OBJS) $(NIC_OBJS) $(OS_OBJS) $(HIF_OBJS) $(PLAT_OBJS) $(MGMT_OBJS)
