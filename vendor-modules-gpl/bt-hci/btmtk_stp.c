// SPDX-License-Identifier: GPL-2.0-only
/*
 * Bluetooth HCI bridge for MediaTek SoC connectivity (CONSYS) behind the
 * vendor WMT/STP stack.
 *
 * The vendor stack (mtk_wmt.ko) powers the chip and multiplexes Bluetooth,
 * GPS, FM and its own control channel over one serial link. Bluetooth is
 * STP channel 0 and carries plain H4 packets. This driver registers an HCI
 * device with the mainline Bluetooth core and moves packets between the two.
 * It replaces the vendor's /dev/stpbt character device, which needs a
 * userspace Bluetooth stack of its own.
 */

#include <linux/firmware.h>
#include <linux/module.h>
#include <linux/skbuff.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>

#include <net/bluetooth/bluetooth.h>
#include <net/bluetooth/hci_core.h>

/* Exported by the vendor WMT/STP module; int-sized enums and booleans there */
#define BTMTK_STP_BT_CHANNEL	0	/* BT_TASK_INDX */
#define BTMTK_WMTDRV_TYPE_BT	0	/* WMTDRV_TYPE_BT */

int mtk_wcn_wmt_func_on(int type);
int mtk_wcn_wmt_func_off(int type);
int mtk_wcn_stp_is_ready(void);
void mtk_wcn_stp_set_bluez(int flags);
int mtk_wcn_stp_register_event_cb(int type, void (*func)(void));
int mtk_wcn_stp_send_data(const u8 *buffer, const u32 length, const u8 type);
int mtk_wcn_stp_receive_data(u8 *buffer, u32 length, u8 type);

#define BTMTK_OP_SET_BDADDR	0xfc1a
#define BTMTK_NVRAM_NAME	"BT_Addr"

struct btmtk_stp {
	struct hci_dev *hdev;
	struct work_struct rx_work;
	bool opened;
	/* H4 reassembly: one packet being collected */
	u8 pkt[1 + HCI_ACL_HDR_SIZE + HCI_MAX_FRAME_SIZE];
	__le16 ssr_handle;	/* of the last Sniff Subrating command */
	unsigned int pkt_len;
	u8 rx_buf[2048];
};

static struct btmtk_stp *btmtk_stp;

/* Header length after the type byte, and the payload length it announces */
static int btmtk_stp_pkt_sizes(const u8 *pkt, unsigned int have,
			       unsigned int *hdr, unsigned int *payload)
{
	switch (pkt[0]) {
	case HCI_EVENT_PKT:
		*hdr = HCI_EVENT_HDR_SIZE;
		if (have >= 1 + *hdr)
			*payload = pkt[2];
		return 0;
	case HCI_ACLDATA_PKT:
		*hdr = HCI_ACL_HDR_SIZE;
		if (have >= 1 + *hdr)
			*payload = get_unaligned_le16(&pkt[3]);
		return 0;
	case HCI_SCODATA_PKT:
		*hdr = HCI_SCO_HDR_SIZE;
		if (have >= 1 + *hdr)
			*payload = pkt[3];
		return 0;
	default:
		return -EILSEQ;
	}
}

/*
 * The controller's answer to Read Local Supported Commands leaves octets 25
 * to 28 empty, as if it had none of the basic LE commands (set event mask,
 * advertising, scanning, connecting, encryption), although it implements
 * them. The core then builds an LE event mask without the advertising and
 * connection events, which the controller rejects. Fill in the commands
 * every LE controller since 4.0 has.
 */
static void btmtk_stp_fixup_event(struct btmtk_stp *bt)
{
	static const u8 le_cmds[4] = { 0xf7, 0xff, 0xff, 0x7f };
	u8 *evt = bt->pkt + 1;		/* event code, length, parameters */
	u8 *cmds;

	if (bt->pkt[0] != HCI_EVENT_PKT)
		return;

	/*
	 * Inquiry Cancel is answered with Command Status instead of Command
	 * Complete. Android's stack aborts on that (the adapter restarted
	 * whenever discovery was cancelled, e.g. when tapping a device to
	 * pair); both events carry four parameter octets, so turn it into the
	 * Command Complete it expects.
	 */
	if (evt[0] == HCI_EV_CMD_STATUS && evt[1] == 4 &&
	    get_unaligned_le16(&evt[4]) == HCI_OP_INQUIRY_CANCEL) {
		u8 status = evt[2];

		evt[0] = HCI_EV_CMD_COMPLETE;
		evt[2] = evt[3];		/* ncmd */
		evt[3] = evt[4];		/* opcode */
		evt[4] = evt[5];
		evt[5] = status;
		return;
	}

	/*
	 * Sniff Subrating that the controller refuses (seen: status 0x1a, the
	 * remote device does not support it) is refused with Command Status
	 * as well, and Android's stack aborts just the same: the adapter
	 * restarted a few seconds after every connection to such a device.
	 * Its Command Complete also carries the connection handle, which the
	 * controller did not send back: take it from the command.
	 */
	if (evt[0] == HCI_EV_CMD_STATUS && evt[1] == 4 &&
	    get_unaligned_le16(&evt[4]) == HCI_OP_SNIFF_SUBRATE) {
		u8 status = evt[2];

		evt[0] = HCI_EV_CMD_COMPLETE;
		evt[1] = 6;
		evt[2] = evt[3];		/* ncmd */
		evt[3] = evt[4];		/* opcode */
		evt[4] = evt[5];
		evt[5] = status;
		memcpy(&evt[6], &bt->ssr_handle, 2);
		bt->pkt_len += 2;
		return;
	}

	if (evt[0] != HCI_EV_CMD_COMPLETE)
		return;

	/*
	 * LE features: the controller advertises Data Length Extension, LL
	 * Privacy and Extended Scanner Filter Policies, but rejects any LE
	 * event mask beyond the five Bluetooth 4.0 events with "unsupported
	 * parameter value". Only 0x1f is accepted, so hide the 4.2 features
	 * whose events the core would ask for.
	 */
	if (evt[1] >= 4 + 8 &&
	    get_unaligned_le16(&evt[3]) == HCI_OP_LE_READ_LOCAL_FEATURES && !evt[5]) {
		evt[6] &= ~(HCI_LE_LL_PRIVACY | HCI_LE_EXT_SCAN_POLICY |
			    HCI_LE_DATA_LEN_EXT);
		return;
	}
	/* ncmd, opcode (2), status, then the 64-octet bitmap */
	if (evt[1] < 4 + 64 ||
	    get_unaligned_le16(&evt[3]) != HCI_OP_READ_LOCAL_COMMANDS || evt[5])
		return;

	cmds = &evt[6];
	/*
	 * Claimed but not usable: LE Read Local P-256 Public Key and LE
	 * Generate DHKey (their events are refused in the LE event mask), and
	 * Get MWS Transport Layer Configuration (fails with status 0x02), and
	 * Read/Write Default Erroneous Data Reporting (answered with Unknown HCI
	 * Command; Android's stack aborts on that for a command the bitmap
	 * advertises).
	 */
	cmds[34] &= ~0x06;
	cmds[30] &= ~0x08;
	cmds[18] &= ~0x0c;
	if (cmds[25] | cmds[26] | cmds[27] | cmds[28])
		return;

	memcpy(&cmds[25], le_cmds, sizeof(le_cmds));
	bt_dev_info(bt->hdev, "supported commands: added the basic LE commands the controller leaves out");
}

/* The STP layer hands over an H4 byte stream, not whole packets */
static void btmtk_stp_rx_bytes(struct btmtk_stp *bt, const u8 *data, int len)
{
	struct hci_dev *hdev = bt->hdev;
	unsigned int hdr, payload, want, n;
	struct sk_buff *skb;

	while (len > 0) {
		if (!bt->pkt_len) {
			bt->pkt[0] = *data++;
			bt->pkt_len = 1;
			len--;
		}

		hdr = 0;
		payload = 0;
		if (btmtk_stp_pkt_sizes(bt->pkt, bt->pkt_len, &hdr, &payload)) {
			bt_dev_err(hdev, "unknown packet type 0x%02x, dropping %d bytes",
				   bt->pkt[0], len);
			hdev->stat.err_rx++;
			bt->pkt_len = 0;
			return;
		}

		want = 1 + hdr;
		if (bt->pkt_len >= want)
			want += payload;
		if (want > sizeof(bt->pkt)) {
			bt_dev_err(hdev, "packet of %u bytes is too long", want);
			hdev->stat.err_rx++;
			bt->pkt_len = 0;
			return;
		}

		n = min_t(unsigned int, len, want - bt->pkt_len);
		memcpy(bt->pkt + bt->pkt_len, data, n);
		bt->pkt_len += n;
		data += n;
		len -= n;

		/* Header complete now? Then the real length is known. */
		if (bt->pkt_len < 1 + hdr)
			continue;
		btmtk_stp_pkt_sizes(bt->pkt, bt->pkt_len, &hdr, &payload);
		if (bt->pkt_len < 1 + hdr + payload)
			continue;

		btmtk_stp_fixup_event(bt);

		skb = bt_skb_alloc(bt->pkt_len - 1, GFP_KERNEL);
		if (!skb) {
			hdev->stat.err_rx++;
			bt->pkt_len = 0;
			continue;
		}
		hci_skb_pkt_type(skb) = bt->pkt[0];
		skb_put_data(skb, bt->pkt + 1, bt->pkt_len - 1);
		bt->pkt_len = 0;
		hci_recv_frame(hdev, skb);
	}
}

static void btmtk_stp_rx_work(struct work_struct *work)
{
	struct btmtk_stp *bt = container_of(work, struct btmtk_stp, rx_work);
	int len;

	while (bt->opened) {
		len = mtk_wcn_stp_receive_data(bt->rx_buf, sizeof(bt->rx_buf),
					       BTMTK_STP_BT_CHANNEL);
		if (len <= 0)
			break;

		bt->hdev->stat.byte_rx += len;
		btmtk_stp_rx_bytes(bt, bt->rx_buf, len);
	}
}

/* Called by the STP layer when Bluetooth data has been queued */
static void btmtk_stp_event_cb(void)
{
	if (btmtk_stp)
		schedule_work(&btmtk_stp->rx_work);
}

static int btmtk_stp_open(struct hci_dev *hdev)
{
	struct btmtk_stp *bt = hci_get_drvdata(hdev);

	if (!mtk_wcn_wmt_func_on(BTMTK_WMTDRV_TYPE_BT)) {
		bt_dev_err(hdev, "WMT could not switch Bluetooth on");
		return -EIO;
	}
	if (!mtk_wcn_stp_is_ready()) {
		bt_dev_err(hdev, "STP is not ready");
		mtk_wcn_wmt_func_off(BTMTK_WMTDRV_TYPE_BT);
		return -EIO;
	}

	mtk_wcn_stp_set_bluez(0);
	bt->opened = true;
	mtk_wcn_stp_register_event_cb(BTMTK_STP_BT_CHANNEL, btmtk_stp_event_cb);

	return 0;
}

static int btmtk_stp_close(struct hci_dev *hdev)
{
	struct btmtk_stp *bt = hci_get_drvdata(hdev);

	mtk_wcn_stp_register_event_cb(BTMTK_STP_BT_CHANNEL, NULL);
	bt->opened = false;
	cancel_work_sync(&bt->rx_work);
	bt->pkt_len = 0;

	mtk_wcn_wmt_func_off(BTMTK_WMTDRV_TYPE_BT);

	return 0;
}

static int btmtk_stp_flush(struct hci_dev *hdev)
{
	return 0;
}

static int btmtk_stp_send(struct hci_dev *hdev, struct sk_buff *skb)
{
	int ret;

	switch (hci_skb_pkt_type(skb)) {
	case HCI_COMMAND_PKT:
		hdev->stat.cmd_tx++;
		if (skb->len >= HCI_COMMAND_HDR_SIZE + 2 &&
		    get_unaligned_le16(skb->data) == HCI_OP_SNIFF_SUBRATE) {
			struct btmtk_stp *bt = hci_get_drvdata(hdev);

			memcpy(&bt->ssr_handle, skb->data + HCI_COMMAND_HDR_SIZE, 2);
		}
		break;
	case HCI_ACLDATA_PKT:
		hdev->stat.acl_tx++;
		break;
	case HCI_SCODATA_PKT:
		hdev->stat.sco_tx++;
		break;
	}

	/* The STP Bluetooth channel carries H4: packet type first */
	memcpy(skb_push(skb, 1), &hci_skb_pkt_type(skb), 1);

	ret = mtk_wcn_stp_send_data(skb->data, skb->len, BTMTK_STP_BT_CHANNEL);
	if (ret != skb->len) {
		bt_dev_err(hdev, "STP took %d of %u bytes", ret, skb->len);
		hdev->stat.err_tx++;
		kfree_skb(skb);
		return ret < 0 ? ret : -EIO;
	}

	hdev->stat.byte_tx += skb->len;
	kfree_skb(skb);

	return 0;
}

static int btmtk_stp_set_bdaddr(struct hci_dev *hdev, const bdaddr_t *bdaddr)
{
	struct sk_buff *skb;

	skb = __hci_cmd_sync(hdev, BTMTK_OP_SET_BDADDR, sizeof(*bdaddr), bdaddr,
			     HCI_INIT_TIMEOUT);
	if (IS_ERR(skb))
		return PTR_ERR(skb);
	kfree_skb(skb);

	return 0;
}

/*
 * The controller comes up with MediaTek's default address. The phone's own
 * one is the first six bytes (most significant first) of the "BT_Addr" NVRAM
 * file, provided through the firmware loader. Without the file the default
 * stays and the core is told that it is not a valid public address.
 *
 * The same record holds what the vendor's Bluetooth HAL sends next, before
 * the reset: the radio configuration (6 bytes at offset 12), the transmit
 * power offsets (3 at 27) and the sleep configuration (7 at 18). Without the
 * last one the controller never sleeps, and the connectivity block keeps its
 * 26 MHz request up through system suspend.
 */
static int btmtk_stp_setup(struct hci_dev *hdev)
{
	static const struct { u16 op; u8 off, len; } rec[] = {
		{ 0xfc79, 12, 6 },	/* radio */
		{ 0xfc93, 27, 3 },	/* transmit power offsets */
		{ 0xfc7a, 18, 7 },	/* sleep */
	};
	const struct firmware *fw;
	bdaddr_t nvram, addr;
	struct sk_buff *skb;
	u8 nv[30];
	bool full;
	int ret, i;

	ret = firmware_request_nowarn(&fw, BTMTK_NVRAM_NAME, &hdev->dev);
	if (ret || fw->size < sizeof(nvram)) {
		bt_dev_warn(hdev, "no %s, keeping the default address", BTMTK_NVRAM_NAME);
		if (!ret)
			release_firmware(fw);
		hci_set_quirk(hdev, HCI_QUIRK_INVALID_BDADDR);
		return 0;
	}

	memcpy(&nvram, fw->data, sizeof(nvram));
	full = fw->size >= sizeof(nv);
	if (full)
		memcpy(nv, fw->data, sizeof(nv));
	release_firmware(fw);
	baswap(&addr, &nvram);

	ret = btmtk_stp_set_bdaddr(hdev, &addr);
	if (ret)
		bt_dev_err(hdev, "setting the address failed (%d)", ret);
	else
		bt_dev_info(hdev, "address %pMR from %s", &addr, BTMTK_NVRAM_NAME);

	for (i = 0; !ret && full && i < ARRAY_SIZE(rec); i++) {
		skb = __hci_cmd_sync(hdev, rec[i].op, rec[i].len, nv + rec[i].off,
				     HCI_INIT_TIMEOUT);
		if (IS_ERR(skb)) {
			bt_dev_warn(hdev, "vendor command %#x failed (%ld)", rec[i].op,
				    PTR_ERR(skb));
			continue;
		}
		kfree_skb(skb);
	}

	return ret;
}

static int __init btmtk_stp_init(void)
{
	struct btmtk_stp *bt;
	struct hci_dev *hdev;
	int ret;

	bt = kzalloc(sizeof(*bt), GFP_KERNEL);
	if (!bt)
		return -ENOMEM;

	hdev = hci_alloc_dev();
	if (!hdev) {
		kfree(bt);
		return -ENOMEM;
	}

	INIT_WORK(&bt->rx_work, btmtk_stp_rx_work);
	bt->hdev = hdev;
	hci_set_drvdata(hdev, bt);

	hdev->bus = HCI_UART;
	hdev->manufacturer = 70;	/* MediaTek */
	hdev->open = btmtk_stp_open;
	hdev->close = btmtk_stp_close;
	hdev->flush = btmtk_stp_flush;
	hdev->send = btmtk_stp_send;
	hdev->setup = btmtk_stp_setup;
	hdev->set_bdaddr = btmtk_stp_set_bdaddr;
	/*
	 * WMT powers the chip off when the last user closes it, and it comes
	 * back with the default address: set the phone's own at every open,
	 * not only the first (Android's stack opens and closes hci0 with every
	 * Bluetooth on/off).
	 */
	hci_set_quirk(hdev, HCI_QUIRK_NON_PERSISTENT_SETUP);

	btmtk_stp = bt;

	ret = hci_register_dev(hdev);
	if (ret) {
		btmtk_stp = NULL;
		hci_free_dev(hdev);
		kfree(bt);
		return ret;
	}

	return 0;
}

static void __exit btmtk_stp_exit(void)
{
	struct btmtk_stp *bt = btmtk_stp;

	hci_unregister_dev(bt->hdev);
	btmtk_stp = NULL;
	hci_free_dev(bt->hdev);
	kfree(bt);
}

module_init(btmtk_stp_init);
module_exit(btmtk_stp_exit);

MODULE_DESCRIPTION("Bluetooth HCI bridge to the MediaTek WMT/STP vendor stack");
MODULE_LICENSE("GPL");
MODULE_FIRMWARE(BTMTK_NVRAM_NAME);
