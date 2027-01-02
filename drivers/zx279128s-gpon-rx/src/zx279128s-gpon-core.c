// SPDX-License-Identifier: GPL-2.0-only
/*
 * Clean-room Stage 3B/3C-prep GPON MAC & SerDes driver for ZX279128S.
 *
 * SAFETY: Strictly RX-only / telemetry / downstream PLOAM sniffer.
 * Keeps BOTH GPON MAC hardware TX kill bits asserted on probe and during
 * rx_init (enforce_tx_kill=1 default), on top of gpio3.2 (OP_TXPOWER_ON LOW)
 * and GN25L95 A2h[0x6e] bit 6 (TX_DISABLE). Stage 3C TX registers are exposed
 * READ-ONLY via `stage3c_regs` until an isolated lab OLT is attached.
 */

#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

#include "zx279128s-gpon-regs.h"

static bool enforce_tx_kill = true;
module_param(enforce_tx_kill, bool, 0444);
MODULE_PARM_DESC(enforce_tx_kill, "Assert GPON hardware TX laser kill bits (default: 1)");

static bool rx_init = true;
module_param(rx_init, bool, 0444);
MODULE_PARM_DESC(rx_init, "Apply RX-only frame delineation, bit order & PLOAM filter init (default: 1)");

static bool serdes_temp_comp;
module_param(serdes_temp_comp, bool, 0444);
MODULE_PARM_DESC(serdes_temp_comp, "Apply stock ZX279128S SerDes temp compensation (0x44/0x40, default: 0)");

static unsigned int poll_ms = 50;
module_param(poll_ms, uint, 0444);
MODULE_PARM_DESC(poll_ms, "PLOAM RX polling interval ms when no IRQ is bound (0=disable, default: 50)");

static char onu_sn[16];
module_param_string(onu_sn, onu_sn, sizeof(onu_sn), 0644);
MODULE_PARM_DESC(onu_sn, "Optional 12-char GPON SN (e.g. ABCD12345678) for Stage 3D lab TX");

static struct platform_device *gpon_pdev;

const char *zx_gpon_onu_state_name(u32 state)
{
	/* Stock zte_gpon_12x_12xs.ko uses 1-indexed G.984.3 states (1=O1..7=O7) */
	static const char *const names[] = {
		"O1-Reset", "O1-Initial", "O2-Standby", "O3-SerialNumber",
		"O4-Ranging", "O5-Operation", "O6-POPUP", "O7-EmergencyStop"
	};

	return names[state & 0x7];
}

const char *zx_gpon_ponwrt_state_name(u32 state)
{
	static const char *const names[] = {
		"o1", "o1", "o2", "o3", "o4", "o5", "o6", "o7"
	};

	return names[state & 0x7];
}

/* ITU-T G.984.3 downstream PLOAM message IDs */
static const char *gpon_ds_ploam_name(u8 msg_id)
{
	switch (msg_id) {
	case 0x01: return "Upstream_Overhead";
	case 0x02: return "Serial_Number_Mask";
	case 0x03: return "Assign_ONU-ID";
	case 0x04: return "Ranging_Time";
	case 0x05: return "Deactivate_ONU-ID";
	case 0x06: return "Disable_Serial_Number";
	case 0x08: return "Encrypted_Port-ID";
	case 0x09: return "Request_Password";
	case 0x0a: return "Assign_Alloc-ID";
	case 0x0b: return "No_Message";
	case 0x0c: return "Popup";
	case 0x0d: return "Request_Key";
	case 0x0e: return "Configure_Port-ID";
	case 0x0f: return "PEE";
	case 0x10: return "Change_Power_Level";
	case 0x11: return "PST";
	case 0x12: return "BER_Interval";
	case 0x13: return "Key_Switching_Time";
	case 0x14: return "Extended_Burst_Length";
	default:   return "Unknown";
	}
}

static void zx_gpon_lock_tx_off_hw(struct zx_gpon_rx *g)
{
	u32 opt = readl(g->glb + ZX_PON_OPT_POWER_CFG);
	u32 laser = readl(g->mac + ZX_GPON_LASER_CTRL);
	u32 v;

	/* Exact reverse of zteGponOnuMacTxConfigSet(0) */
	v = readl(g->mac + ZX_GPON_TX_CFG_E8);
	writel(v & ~0x0000ffffu, g->mac + ZX_GPON_TX_CFG_E8);
	v = readl(g->mac + ZX_GPON_TX_CFG_FC);
	writel(v & ~0x0000007fu, g->mac + ZX_GPON_TX_CFG_FC);
	v = readl(g->mac + ZX_GPON_TX_CFG_04);
	writel(v & ~BIT(0), g->mac + ZX_GPON_TX_CFG_04);
	v = readl(g->mac + ZX_GPON_TX_CFG_0C);
	writel(v & ~BIT(0), g->mac + ZX_GPON_TX_CFG_0C);
	v = readl(g->mac + ZX_GPON_TX_CFG_F4);
	writel(v & ~BIT(0), g->mac + ZX_GPON_TX_CFG_F4);

	writel(laser | ZX_GPON_LASER_FORCE_CLOSE_BIT, g->mac + ZX_GPON_LASER_CTRL);
	writel((opt & ~ZX_PON_OPT_POWER_EN_BIT) | ZX_PON_OPT_POWER_OFF_BIT,
	       g->glb + ZX_PON_OPT_POWER_CFG);
	/* Verified live: gpio3.2 is active-HIGH hard TX_DISABLE (1=OFF, 0=ON) */
	if (g->gpio3)
		writel(ZX_GPIO3_OP_TXPOWER_BIT, g->gpio3 + ZX_GPIO_SET);
	g->tx_kill_applied = true;
}

static void zx_gpon_lock_tx_off(struct zx_gpon_rx *g)
{
	g->allow_lab_tx = false;
	zx_gpon_net_set_omci_carrier(g, false);
	zx_gpon_lock_tx_off_hw(g);
	gn25l95_set_lab_tx(false);
}

static void zx_gpon_bwmap_set(struct zx_gpon_rx *g, u32 idx, u16 alloc_id, bool en)
{
	u32 reg, shift, v;

	if (idx == 0) {
		reg = ZX_GPON_BWMAP_ENTRY0;
		shift = 0;
	} else {
		reg = ZX_GPON_BWMAP_ENTRY_BASE + (((idx - 1) >> 1) << 2);
		shift = ((idx - 1) & 1) ? 16 : 0;
	}

	v = readl(g->mac + reg);
	v &= ~(0x1fffu << shift);
	v |= (((u32)(en ? 1 : 0) << 12) | (alloc_id & 0xfffu)) << shift;
	writel(v, g->mac + reg);
}

static void zx_gpon_bwmap_tcont_set(struct zx_gpon_rx *g, u32 idx, u32 tcont)
{
	u32 reg = ZX_GPON_BWMAP_TCONT_MAP0 + ((idx / 5) << 2);
	u32 shift = (idx % 5) * 6;
	u32 v = readl(g->mac + reg);

	v &= ~(0x3fu << shift);
	v |= (tcont & 0x3fu) << shift;
	writel(v, g->mac + reg);
}

static void zx_gpon_set_state_id(struct zx_gpon_rx *g, u8 onu_id, u8 state)
{
	u32 v = readl(g->mac + ZX_GPON_ONU_STATE_ID);

	v &= ~0x00ff0007u;
	v |= ((u32)onu_id << 16) | (state & 0x7);
	writel(v, g->mac + ZX_GPON_ONU_STATE_ID);
}

static void zx_gpon_load_sn(struct zx_gpon_rx *g)
{
	u32 w0 = ((u32)g->onu_sn[0] << 24) | ((u32)g->onu_sn[1] << 16) |
		 ((u32)g->onu_sn[2] << 8) | g->onu_sn[3];
	u32 w1 = ((u32)g->onu_sn[4] << 24) | ((u32)g->onu_sn[5] << 16) |
		 ((u32)g->onu_sn[6] << 8) | g->onu_sn[7];

	writel(w0, g->mac + ZX_GPON_SERIAL_NUM_W0);
	writel(w1, g->mac + ZX_GPON_SERIAL_NUM_W1);
}

static void zx_gpon_apply_preamble(struct zx_gpon_rx *g, u8 t3_cnt)
{
	/* zteGponPonMngPreambleSet (0x25c0..0x25f4): counts are in BITS (bytes << 3)! */
	u32 t1_bits = (u32)g->ovh_t1 << 3;
	u32 t2_bits = (u32)g->ovh_t2 << 3;
	u32 t3_bits = (u32)t3_cnt << 3;
	u32 w0 = ((t1_bits & 0xffu) << 18) | ((t2_bits & 0xffu) << 10) | (t3_bits & 0x3ffu);
	u32 delim = ((u32)g->ovh_delim[0] << 16) |
		    ((u32)g->ovh_delim[1] << 8) | g->ovh_delim[2];

	writel(g->ovh_t3_pat ? g->ovh_t3_pat : 0xaa, g->mac + ZX_GPON_TX_PREAMBLE_W1);
	writel(w0, g->mac + ZX_GPON_TX_PREAMBLE_W0);
	writel(delim, g->mac + ZX_GPON_TX_DELIM_PAT);
	writel(3u, g->mac + ZX_GPON_TX_DELIM_LEN);
	writel(1u, g->mac + ZX_GPON_TX_PLO_RD_REQ);
}

static void zx_gpon_set_eqd_bits(struct zx_gpon_rx *g, u32 eqd_bits)
{
	/* Exact formula from zteGponOnuMacRxEqualizationDelaySet (0x1080c) */
	u32 q = (eqd_bits >> 3) & 0xfffffu;
	u32 rem = eqd_bits & 7u;
	u32 frames = q / 19440u;
	u32 bytes = q % 19440u;
	u32 val = (rem << 21) | ((frames & 0x1fu) << 16) | bytes;

	writel(val, g->mac + ZX_GPON_RX_EQD);
	g->last_eqd_bits = eqd_bits;
}

static int zx_gpon_tx_ploam(struct zx_gpon_rx *g, u8 onu_id, u8 msg_id, const u8 data[10])
{
	int tries;
	u32 w0, w1, w2;

	if (!g->allow_lab_tx)
		return -EPERM;

	for (tries = 0; tries < 50; tries++) {
		if (!readl(g->mac + ZX_GPON_TX_PLOAM_CTRL))
			break;
		udelay(50);
	}
	if (readl(g->mac + ZX_GPON_TX_PLOAM_CTRL))
		return -EBUSY;

	w0 = ((u32)onu_id << 24) | ((u32)msg_id << 16) | ((u32)data[0] << 8) | data[1];
	w1 = ((u32)data[2] << 24) | ((u32)data[3] << 16) | ((u32)data[4] << 8) | data[5];
	w2 = ((u32)data[6] << 24) | ((u32)data[7] << 16) | ((u32)data[8] << 8) | data[9];
	writel(w0, g->mac + ZX_GPON_TX_PLOAM_W0);
	writel(w1, g->mac + ZX_GPON_TX_PLOAM_W1);
	writel(w2, g->mac + ZX_GPON_TX_PLOAM_W2);
	writel(1u, g->mac + ZX_GPON_TX_PLOAM_CTRL);
	g->tx_ploam_cnt++;
	return 0;
}

static int zx_gpon_parse_sn(const char *s, u8 out[8])
{
	char hex[9];
	int i;

	if (!s || strlen(s) < 12)
		return -EINVAL;
	for (i = 0; i < 4; i++)
		out[i] = (u8)s[i];
	memcpy(hex, s + 4, 8);
	hex[8] = '\0';
	return hex2bin(out + 4, hex, 4);
}

static void zx_gpon_ploam_work_fn(struct work_struct *work)
{
	struct zx_gpon_rx *g = container_of(work, struct zx_gpon_rx, ploam_work);
	struct zx_ploam_entry *snap;
	unsigned long flags;
	u32 alarm, count, start, i;

	alarm = readl(g->mac + ZX_GPON_RX_ALARM_STATUS) & 0x3f;
	if (g->allow_lab_tx && (alarm & (ZX_GPON_ALARM0_BIT | ZX_GPON_ALARM1_BIT))) {
		dev_warn(g->dev, "LOS/LOF alarm=0x%02x while armed; killing lab TX!\n", alarm);
		zx_gpon_lock_tx_off(g);
		zx_gpon_set_state_id(g, 0xff, ZX_GPON_O1_INITIAL);
		return;
	}

	snap = kmalloc_array(ZX_PLOAM_RING_SIZE, sizeof(*snap), GFP_KERNEL);
	if (!snap)
		return;

	spin_lock_irqsave(&g->lock, flags);
	count = g->ring_count;
	start = (g->ring_head + ZX_PLOAM_RING_SIZE - count) % ZX_PLOAM_RING_SIZE;
	for (i = 0; i < count; i++)
		snap[i] = g->ring[(start + i) % ZX_PLOAM_RING_SIZE];
	spin_unlock_irqrestore(&g->lock, flags);

	for (i = 0; i < count; i++) {
		const struct zx_ploam_entry *e = &snap[i];
		u32 st_id = readl(g->mac + ZX_GPON_ONU_STATE_ID);
		u8 cur_id = (st_id >> 16) & 0xff;
		u8 cur_st = st_id & 0x7;

		if (e->seq <= g->last_ploam_seq)
			continue;
		g->last_ploam_seq = e->seq;

		switch (e->msg_id) {
		case 0x01: /* Upstream_Overhead */
			g->ovh_guard = e->data[0];
			g->ovh_t1 = e->data[1];
			g->ovh_t2 = e->data[2];
			g->ovh_t3_pat = e->data[3];
			g->ovh_delim[0] = e->data[4];
			g->ovh_delim[1] = e->data[5];
			g->ovh_delim[2] = e->data[6];
			g->ovh_pre_eqd = (e->data[7] & 0x20) ?
					 (((u16)e->data[8] << 8) | e->data[9]) : 0;
			g->has_overhead = true;
			if (g->allow_lab_tx && cur_st == ZX_GPON_O2_STANDBY) {
				u8 t3 = g->ext_t3_sync ? g->ext_t3_sync : 0x77;

				zx_gpon_apply_preamble(g, t3);
				writel(g->ovh_pre_eqd, g->mac + ZX_GPON_PRE_EQD);
				zx_gpon_load_sn(g);
				zx_gpon_set_state_id(g, 0xff, ZX_GPON_O3_SERIAL_NUM);
				dev_info(g->dev, "Stage3D: O2->O3 (t3=0x%02x delim=%*phN pre_eqd=%u)\n",
					 t3, 3, g->ovh_delim, g->ovh_pre_eqd);
			}
			break;
		case 0x14: /* Extended_Burst_Length */
			g->ext_t3_sync = e->data[0];
			g->ext_t3_oper = e->data[1];
			break;
		case 0x03: /* Assign_ONU-ID */
			if (g->allow_lab_tx && g->onu_sn_set &&
			    cur_st == ZX_GPON_O3_SERIAL_NUM &&
			    !memcmp(&e->data[1], g->onu_sn, 8)) {
				u8 assigned = e->data[0];

				/* Match stock zteGponPonMngOnuIdMsg (cputype==3):
				 * disable idx 40 (0xfe), bind idx 0 -> assigned ONU-ID,
				 * map alloc idx 0 -> tcont 0.
				 */
				zx_gpon_bwmap_set(g, 40, 0xfe, false);
				zx_gpon_set_state_id(g, assigned, ZX_GPON_O4_RANGING);
				zx_gpon_bwmap_set(g, 0, assigned, true);
				zx_gpon_bwmap_tcont_set(g, 0, 0);
				dev_info(g->dev, "Stage3D: O3->O4 Assign_ONU-ID=%u\n", assigned);
			}
			break;
		case 0x04: /* Ranging_Time */
			if (g->allow_lab_tx && e->onu_id == cur_id && !(e->data[0] & 0x01)) {
				u32 eqd = ((u32)e->data[1] << 24) | ((u32)e->data[2] << 16) |
					  ((u32)e->data[3] << 8) | e->data[4];

				if (cur_st == ZX_GPON_O4_RANGING || eqd != g->last_eqd_bits) {
					zx_gpon_set_eqd_bits(g, eqd);
					if (g->ext_t3_oper)
						zx_gpon_apply_preamble(g, g->ext_t3_oper);
					zx_gpon_set_state_id(g, cur_id, ZX_GPON_O5_OPERATION);
					dev_info(g->dev, "Stage3D: O4->O5 ONLINE onu=%u EqD=%u bits\n",
						 cur_id, eqd);
				}
			}
			break;
		case 0x0e: /* Configure_Port-ID (OMCC) */
			if (g->allow_lab_tx && e->onu_id == cur_id) {
				u16 port_id = ((u16)e->data[1] << 4) | (e->data[2] >> 4);
				bool activate = !!(e->data[0] & 0x01);

				if (e->msg_id == g->last_ack_id &&
				    !memcmp(e->data, g->last_ack_data, 10) &&
				    (e->ts_ms - g->last_ack_ts_ms) < 100)
					break;

				if (activate) {
					u32 cfg = readl(g->mac + ZX_GPON_OMCI_PORT_CFG);

					cfg &= ~(ZX_GPON_OMCI_PORT_ID_MASK | ZX_GPON_OMCI_DROP_BIT);
					cfg |= ((u32)port_id << 20) | BIT(0);
					writel(cfg, g->mac + ZX_GPON_OMCI_PORT_CFG);
					writel(1u, g->mac + ZX_GPON_PORT_ID_VALID(port_id));
					g->omcc_port_id = port_id;
					g->omcc_valid = true;
					zx_gpon_net_set_omci_carrier(g, true);
				} else {
					writel(0u, g->mac + ZX_GPON_PORT_ID_VALID(port_id));
					if (g->omcc_valid && g->omcc_port_id == port_id) {
						g->omcc_valid = false;
						g->omcc_port_id = 0;
						zx_gpon_net_set_omci_carrier(g, false);
					}
				}
				{
					u8 ack[10] = { 0 };

					ack[0] = e->msg_id;
					memcpy(&ack[1], e->data, 9);
					zx_gpon_tx_ploam(g, cur_id, 0x09, ack);
					g->last_ack_id = e->msg_id;
					memcpy(g->last_ack_data, e->data, 10);
					g->last_ack_ts_ms = e->ts_ms;
					dev_info(g->dev,
						 "Stage3E: OMCC Port-ID=%u act=%u (10000=%08x valid=%08x) ACK sent\n",
						 port_id, activate ? 1 : 0,
						 readl(g->mac + ZX_GPON_OMCI_PORT_CFG),
						 readl(g->mac + ZX_GPON_PORT_ID_VALID(port_id)));
				}
			}
			break;
		case 0x0a: /* Assign_Alloc-ID */
			if (g->allow_lab_tx && e->onu_id == cur_id) {
				u16 alloc_id = ((u16)e->data[0] << 4) | (e->data[1] >> 4);
				u8 alloc_type = e->data[2];

				if (e->msg_id == g->last_ack_id &&
				    !memcmp(e->data, g->last_ack_data, 10) &&
				    (e->ts_ms - g->last_ack_ts_ms) < 100)
					break;

				if (alloc_type == 0xff) {
					zx_gpon_bwmap_set(g, 1, alloc_id, false);
					if (g->data_alloc_id == alloc_id)
						g->data_alloc_id = 0;
				} else if (alloc_type == 1) {
					zx_gpon_bwmap_set(g, 1, alloc_id, true);
					zx_gpon_bwmap_tcont_set(g, 1, 1);
					g->data_alloc_id = alloc_id;
				}
				{
					u8 ack[10] = { 0 };

					ack[0] = e->msg_id;
					memcpy(&ack[1], e->data, 9);
					zx_gpon_tx_ploam(g, cur_id, 0x09, ack);
					g->last_ack_id = e->msg_id;
					memcpy(g->last_ack_data, e->data, 10);
					g->last_ack_ts_ms = e->ts_ms;
					dev_info(g->dev,
						 "Stage3E: Alloc-ID=%u type=%u (14080=%08x 14180=%08x) ACK sent\n",
						 alloc_id, alloc_type,
						 readl(g->mac + ZX_GPON_BWMAP_ENTRY_BASE),
						 readl(g->mac + ZX_GPON_BWMAP_TCONT_MAP0));
				}
			}
			break;
		case 0x08: /* Encrypted_Port-ID */
		case 0x12: /* BER_Interval */
			if (g->allow_lab_tx && e->onu_id == cur_id) {
				if (e->msg_id == g->last_ack_id &&
				    !memcmp(e->data, g->last_ack_data, 10) &&
				    (e->ts_ms - g->last_ack_ts_ms) < 100)
					break;
				{
					u8 ack[10] = { 0 };

					ack[0] = e->msg_id;
					memcpy(&ack[1], e->data, 9);
					zx_gpon_tx_ploam(g, cur_id, 0x09, ack);
					g->last_ack_id = e->msg_id;
					memcpy(g->last_ack_data, e->data, 10);
					g->last_ack_ts_ms = e->ts_ms;
					dev_info(g->dev, "Stage3D: ACK sent for msg 0x%02x (onu=%u)\n",
						 e->msg_id, cur_id);
				}
			}
			break;
		case 0x05: /* Deactivate_ONU-ID */
			if (g->allow_lab_tx && (e->onu_id == cur_id || e->onu_id == 0xff)) {
				zx_gpon_net_set_omci_carrier(g, false);
				if (g->omcc_valid) {
					writel(0u, g->mac + ZX_GPON_PORT_ID_VALID(g->omcc_port_id));
					g->omcc_valid = false;
					g->omcc_port_id = 0;
				}
				zx_gpon_bwmap_set(g, 1, 0, false);
				zx_gpon_bwmap_tcont_set(g, 1, 40);
				g->data_alloc_id = 0;
				zx_gpon_bwmap_set(g, 0, 0xff, false);
				zx_gpon_bwmap_set(g, 40, 0xfe, true);
				zx_gpon_bwmap_tcont_set(g, 0, 40);
				zx_gpon_set_state_id(g, 0xff, ZX_GPON_O2_STANDBY);
				dev_info(g->dev, "Stage3D: Deactivate -> O2\n");
			}
			break;
		case 0x06: /* Disable_Serial_Number */
			if (g->onu_sn_set && !memcmp(&e->data[1], g->onu_sn, 8) &&
			    e->data[0] == 0xff) {
				dev_warn(g->dev, "Stage3D: Disable_SN -> O7 + TX kill!\n");
				zx_gpon_lock_tx_off(g);
				zx_gpon_set_state_id(g, 0xff, ZX_GPON_O7_EMERGENCY);
			}
			break;
		default:
			break;
		}
	}
	kfree(snap);
}

u32 zx_gpon_serdes_err_cnt(struct zx_gpon_rx *g)
{
	u32 lo = readl(g->serdes + ZX_SERDES_ERR_LO);
	u32 hi = readl(g->serdes + ZX_SERDES_ERR_HI);

	return (hi << 16) | (lo >> 16);
}

static int zx_gpon_drain_ploam_locked(struct zx_gpon_rx *g)
{
	int drained = 0;

	while (drained < ZX_PLOAM_MAX_DRAIN) {
		u32 st = readl(g->mac + ZX_GPON_PLOAM_FIFO_ST);
		struct zx_ploam_entry *e;
		u32 w0, w1, w2;

		if (!(st & ZX_GPON_PLOAM_FIFO_READY))
			break;

		w0 = readl(g->mac + ZX_GPON_PLOAM_MSG_W0);
		w1 = readl(g->mac + ZX_GPON_PLOAM_MSG_W1);
		w2 = readl(g->mac + ZX_GPON_PLOAM_MSG_W2);

		/* Acknowledge/pop current FIFO entry while preserving upper bits */
		writel(st & ~ZX_GPON_PLOAM_FIFO_CLR_MASK, g->mac + ZX_GPON_PLOAM_FIFO_ST);

		e = &g->ring[g->ring_head];
		e->seq = ++g->ploam_seq;
		e->ts_ms = ktime_to_ms(ktime_get_boottime());
		e->onu_id = (w0 >> 24) & 0xff;
		e->msg_id = (w0 >> 16) & 0xff;
		e->data[0] = (w0 >> 8) & 0xff;
		e->data[1] = w0 & 0xff;
		e->data[2] = (w1 >> 24) & 0xff;
		e->data[3] = (w1 >> 16) & 0xff;
		e->data[4] = (w1 >> 8) & 0xff;
		e->data[5] = w1 & 0xff;
		e->data[6] = (w2 >> 24) & 0xff;
		e->data[7] = (w2 >> 16) & 0xff;
		e->data[8] = (w2 >> 8) & 0xff;
		e->data[9] = w2 & 0xff;

		g->ring_head = (g->ring_head + 1) % ZX_PLOAM_RING_SIZE;
		if (g->ring_count < ZX_PLOAM_RING_SIZE)
			g->ring_count++;
		else
			g->ploam_dropped++;

		drained++;
	}

	return drained;
}

static irqreturn_t zx_gpon_rx_irq(int irq, void *dev_id)
{
	struct zx_gpon_rx *g = dev_id;
	u32 top_st, top_mask, top_act;
	u32 st, mask, act;
	unsigned long flags;

	top_st = readl(g->glb + ZX_PON_TOP_INT_STATUS);
	top_mask = readl(g->glb + ZX_PON_TOP_INT_MASK);
	top_act = top_st & ~top_mask;
	if (!(top_act & ZX_PON_TOP_IRQ_GMAC))
		return IRQ_NONE;

	spin_lock_irqsave(&g->lock, flags);
	st = readl(g->mac + ZX_GPON_INT_STATUS);
	mask = readl(g->mac + ZX_GPON_INT_MASK);
	act = st & ZX_GPON_INT_VALID_MASK & ~mask;

	g->irq_cnt++;
	g->last_int_stat = st;

	if (act & ZX_GPON_INT_ALARM0) {
		g->alarm0_cnt++;
		writel(ZX_GPON_INT_ALARM0, g->mac + ZX_GPON_INT_STATUS);
		if (g->allow_lab_tx) {
			zx_gpon_lock_tx_off_hw(g);
			schedule_work(&g->ploam_work);
		}
	}
	if (act & ZX_GPON_INT_ALARM1) {
		g->alarm1_cnt++;
		writel(ZX_GPON_INT_ALARM1, g->mac + ZX_GPON_INT_STATUS);
		if (g->allow_lab_tx)
			schedule_work(&g->ploam_work);
	}
	if (act & ZX_GPON_INT_EVT8) {
		g->evt8_cnt++;
		writel(ZX_GPON_INT_EVT8, g->mac + ZX_GPON_INT_STATUS);
	}
	if (act & ZX_GPON_INT_PLOAM_RX) {
		if (zx_gpon_drain_ploam_locked(g) > 0)
			schedule_work(&g->ploam_work);
	}

	if (act & (ZX_GPON_INT_ERR0 | ZX_GPON_INT_ERR1 | ZX_GPON_INT_EVT2 | ZX_GPON_INT_EVT3))
		writel(act & 0x0f, g->mac + ZX_GPON_INT_STATUS);

	spin_unlock_irqrestore(&g->lock, flags);
	return IRQ_HANDLED;
}

static void zx_gpon_poll_fn(struct work_struct *work)
{
	struct zx_gpon_rx *g = container_of(work, struct zx_gpon_rx, poll_work.work);
	unsigned long flags;

	spin_lock_irqsave(&g->lock, flags);
	zx_gpon_drain_ploam_locked(g);
	spin_unlock_irqrestore(&g->lock, flags);

	if (g->polling && poll_ms)
		schedule_delayed_work(&g->poll_work, msecs_to_jiffies(poll_ms));
}

static void zx_gpon_rx_mac_init(struct zx_gpon_rx *g)
{
	u32 val;

	/*
	 * Configure UBWT / TX PLOAM / preamble control BEFORE enabling RX
	 * frame delineation so downstream broadcast SN grants arriving in O1
	 * cannot stall the 40-entry BWmap FIFO at wr=0x28 / rd=0x24.
	 * All 4 hardware TX kill locks remain ON until lab_tx_arm=1.
	 */
	val = readl(g->mac + ZX_GPON_UBWT_START_CHECK);
	writel(val | BIT(4) | 0x0fu, g->mac + ZX_GPON_UBWT_START_CHECK);
	val = readl(g->mac + 0x18064);
	writel(val & ~0x3u, g->mac + 0x18064);
	writel(1u, g->mac + ZX_GPON_TX_PLO_RD_REQ);

	/* Frame delineation thresholds: M1=2, M2=5, plus RX bit order=1 (verified live) */
	val = readl(g->mac + ZX_GPON_RX_PSA_CFG);
	val &= ~(ZX_GPON_RX_PSA_M1_MASK | ZX_GPON_RX_PSA_M2_MASK);
	val |= ZX_GPON_RX_BIT_ORDER_BIT |
	       (2u << ZX_GPON_RX_PSA_M1_SHIFT) | (5u << ZX_GPON_RX_PSA_M2_SHIFT);
	writel(val, g->mac + ZX_GPON_RX_PSA_CFG);

	/* Downstream PLOAM RX filter config: [2:0]=0, bit3=1 */
	val = readl(g->mac + ZX_GPON_RX_PLOAM_CFG);
	val &= ~ZX_GPON_RX_PLOAM_CFG_MASK;
	val |= ZX_GPON_RX_PLOAM_CFG_INIT;
	writel(val, g->mac + ZX_GPON_RX_PLOAM_CFG);

	/* Clear pending RX interrupt status bits before unmasking */
	writel(ZX_GPON_INT_RX_ENABLE_MASK, g->mac + ZX_GPON_INT_STATUS);

	g->rx_init_applied = true;
}

static ssize_t summary_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct zx_gpon_rx *g = dev_get_drvdata(dev);
	u32 pll = readl(g->serdes + ZX_SERDES_PLL_STATUS);
	u32 rxst = readl(g->serdes + ZX_SERDES_RX_STATUS);
	u32 opt = readl(g->glb + ZX_PON_OPT_POWER_CFG);
	u32 laser = readl(g->mac + ZX_GPON_LASER_CTRL);
	u32 st_id = readl(g->mac + ZX_GPON_ONU_STATE_ID);
	u32 alarm = readl(g->mac + ZX_GPON_RX_ALARM_STATUS) & 0x3f;
	u32 state = st_id & 0x7;
	unsigned long flags;
	u64 pseq, pdrop;
	u32 irq_cnt, a0, a1, e8;

	spin_lock_irqsave(&g->lock, flags);
	pseq = g->ploam_seq;
	pdrop = g->ploam_dropped;
	irq_cnt = g->irq_cnt;
	a0 = g->alarm0_cnt;
	a1 = g->alarm1_cnt;
	e8 = g->evt8_cnt;
	spin_unlock_irqrestore(&g->lock, flags);

	return sysfs_emit(buf,
		"pll_lock=%u rx_ready=%u serdes_err=%u onu_state=%u(%s) onu_id=%u "
		"opt_pwr_off=%u tx_force_close=%u rx_init=%u crm_2c=0x%08x "
		"alarm=0x%02x(b5=%u,b4=%u) irq=%d irq_cnt=%u a0=%u a1=%u e8=%u "
		"ploam_cap=%llu ploam_drop=%llu "
		"gtc=%u psyn=%u fp8k=%u dsyn=%u sf=%u sf_diff=%u "
		"bip_err=%u bip_frm=%u fec_cb=%u fec_cw=%u fec_ucw=%u fec_tot=%u "
		"ploam_dn=%u ploam_bcast=%u ploam_onuid=%u ploam_idle=%u "
		"ploam_full=%u ploam_crc=%u gem_idle=%u gem_valid=%u\n",
		!!(pll & ZX_SERDES_PLL_LOCK_BIT),
		!!(rxst & ZX_SERDES_RX_READY_BIT),
		zx_gpon_serdes_err_cnt(g),
		state, zx_gpon_onu_state_name(state),
		(st_id >> 16) & 0xff,
		!!(opt & ZX_PON_OPT_POWER_OFF_BIT),
		!!(laser & ZX_GPON_LASER_FORCE_CLOSE_BIT),
		g->rx_init_applied ? 1 : 0,
		g->crm_rst_ctrl,
		alarm, !!(alarm & ZX_GPON_ALARM0_BIT), !!(alarm & ZX_GPON_ALARM1_BIT),
		g->irq, irq_cnt, a0, a1, e8,
		pseq, pdrop,
		readl(g->mac + ZX_GPON_DN_GTC_CNT),
		readl(g->mac + ZX_GPON_DN_PSYN_CNT),
		readl(g->mac + ZX_GPON_DN_8K_FP_CNT),
		readl(g->mac + ZX_GPON_DN_DSYN_CNT),
		readl(g->mac + ZX_GPON_RX_SF_CNT),
		readl(g->mac + ZX_GPON_DN_SF_DIFF) & 0xffff,
		readl(g->mac + ZX_GPON_BIP_STATUS),
		readl(g->mac + ZX_GPON_BIP_CHECK_FRAMES) & 0xffff,
		readl(g->mac + ZX_GPON_FEC_CORR_BYTES),
		readl(g->mac + ZX_GPON_FEC_CORR_WORDS),
		readl(g->mac + ZX_GPON_FEC_UNCORR_WORDS),
		readl(g->mac + ZX_GPON_FEC_TOTAL_WORDS),
		readl(g->mac + ZX_GPON_PLOAM_DN_CNT) & 0xffff,
		readl(g->mac + ZX_GPON_PLOAM_BROAD_CNT) & 0xff,
		readl(g->mac + ZX_GPON_PLOAM_ONUID_CNT) & 0xff,
		readl(g->mac + ZX_GPON_PLOAM_IDLE_CNT) & 0xff,
		readl(g->mac + ZX_GPON_PLOAM_LOST_FULL) & 0xff,
		readl(g->mac + ZX_GPON_PLOAM_LOST_CRC) & 0xff,
		readl(g->mac + ZX_GPON_GEM_IDLE_CNT),
		readl(g->mac + ZX_GPON_GEM_VALID_CNT));
}
static DEVICE_ATTR_RO(summary);

static void zx_gpon_apply_temp_comp(struct zx_gpon_rx *g)
{
	u32 cal, r44, r40;

	/* Stock plat_128s.ko zx_pon_clk_reset_init (cputype==3, ~10-58 C) */
	cal = (readl(g->serdes + ZX_SERDES_PLL_STATUS) >> 18) & 0x3f;
	if (cal > 0)
		cal -= 1;
	r44 = readl(g->serdes + 0x44);
	writel((r44 & ~0x003f0000u) | (cal << 16), g->serdes + 0x44);
	r40 = readl(g->serdes + 0x40);
	writel(r40 | BIT(26), g->serdes + 0x40);
	g->serdes_init_applied = true;
}

static ssize_t serdes_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct zx_gpon_rx *g = dev_get_drvdata(dev);
	u32 pll = readl(g->serdes + ZX_SERDES_PLL_STATUS);
	u32 rxst = readl(g->serdes + ZX_SERDES_RX_STATUS);

	return sysfs_emit(buf,
		"pll_lock=%u rx_ready=%u err_cnt=%u temp_comp=%u\n"
		"r00=0x%08x r04=0x%08x r08=0x%08x r0c=0x%08x r10=0x%08x r14=0x%08x\n"
		"r18=0x%08x r1c=0x%08x r20=0x%08x r24=0x%08x r28=0x%08x r2c=0x%08x\n"
		"r30=0x%08x r34=0x%08x r38=0x%08x r3c=0x%08x r40=0x%08x r44=0x%08x\n"
		"r48=0x%08x r4c=0x%08x r50=0x%08x r54=0x%08x r58=0x%08x r5c=0x%08x\n"
		"r60=0x%08x r64=0x%08x r68=0x%08x r6c=0x%08x r70=0x%08x\n",
		!!(pll & ZX_SERDES_PLL_LOCK_BIT),
		!!(rxst & ZX_SERDES_RX_READY_BIT),
		zx_gpon_serdes_err_cnt(g),
		g->serdes_init_applied ? 1 : 0,
		readl(g->serdes + 0x00), readl(g->serdes + 0x04),
		readl(g->serdes + 0x08), readl(g->serdes + 0x0c),
		readl(g->serdes + 0x10), readl(g->serdes + 0x14),
		readl(g->serdes + 0x18), readl(g->serdes + 0x1c),
		readl(g->serdes + 0x20), readl(g->serdes + 0x24),
		readl(g->serdes + 0x28), readl(g->serdes + 0x2c),
		readl(g->serdes + 0x30), readl(g->serdes + 0x34),
		readl(g->serdes + 0x38), readl(g->serdes + 0x3c),
		readl(g->serdes + 0x40), readl(g->serdes + 0x44),
		readl(g->serdes + 0x48), readl(g->serdes + 0x4c),
		readl(g->serdes + 0x50), readl(g->serdes + 0x54),
		readl(g->serdes + 0x58), readl(g->serdes + 0x5c),
		readl(g->serdes + 0x60), readl(g->serdes + 0x64),
		rxst, readl(g->serdes + 0x6c), pll);
}
static DEVICE_ATTR_RO(serdes);

static ssize_t serdes_err_reset_store(struct device *dev, struct device_attribute *attr,
				      const char *buf, size_t count)
{
	struct zx_gpon_rx *g = dev_get_drvdata(dev);
	unsigned long v;
	u32 r40;

	if (kstrtoul(buf, 0, &v) || v != 1)
		return -EINVAL;

	r40 = readl(g->serdes + ZX_SERDES_ERR_RST);
	writel(r40 & ~ZX_SERDES_ERR_RST_BIT, g->serdes + ZX_SERDES_ERR_RST);
	writel(r40 | ZX_SERDES_ERR_RST_BIT, g->serdes + ZX_SERDES_ERR_RST);
	return count;
}
static DEVICE_ATTR_WO(serdes_err_reset);

static ssize_t tx_kill_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct zx_gpon_rx *g = dev_get_drvdata(dev);
	u32 opt = readl(g->glb + ZX_PON_OPT_POWER_CFG);
	u32 laser = readl(g->mac + ZX_GPON_LASER_CTRL);
	u32 gdat = g->gpio3 ? readl(g->gpio3 + ZX_GPIO_DATA) : 0;
	bool cal = false, tx_dis = true;
	s32 t = 0;
	u32 v = 0, b = 0, tp = 0, rp = 0;

	gn25l95_read_sff8472(&t, &v, &b, &tp, &rp, &cal, &tx_dis);

	return sysfs_emit(buf,
		"enforced=%u allow_lab_tx=%u opt_pwr_cfg=0x%08x (off=%u) "
		"laser_ctrl=0x%08x (force_close=%u) gpio3_2=%u gn25_tx_dis=%u "
		"sn_set=%u has_ovh=%u eqd_bits=%u tx_ploam=%u\n",
		g->tx_kill_applied ? 1 : 0,
		g->allow_lab_tx ? 1 : 0,
		opt, !!(opt & ZX_PON_OPT_POWER_OFF_BIT),
		laser, !!(laser & ZX_GPON_LASER_FORCE_CLOSE_BIT),
		!!(gdat & ZX_GPIO3_OP_TXPOWER_BIT),
		tx_dis ? 1 : 0,
		g->onu_sn_set ? 1 : 0,
		g->has_overhead ? 1 : 0,
		g->last_eqd_bits,
		g->tx_ploam_cnt);
}
static DEVICE_ATTR_RO(tx_kill);

static ssize_t lab_tx_arm_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct zx_gpon_rx *g = dev_get_drvdata(dev);
	unsigned long v;
	u32 alarm, opt, laser;
	int ret;

	if (kstrtoul(buf, 0, &v) || v > 1)
		return -EINVAL;

	if (v == 0) {
		zx_gpon_lock_tx_off(g);
		if (g->omcc_valid) {
			writel(0u, g->mac + ZX_GPON_PORT_ID_VALID(g->omcc_port_id));
			g->omcc_valid = false;
			g->omcc_port_id = 0;
		}
		zx_gpon_bwmap_set(g, 1, 0, false);
		zx_gpon_bwmap_tcont_set(g, 1, 40);
		g->data_alloc_id = 0;
		zx_gpon_bwmap_set(g, 0, 0xff, false);
		zx_gpon_bwmap_set(g, 40, 0xfe, true);
		zx_gpon_bwmap_tcont_set(g, 0, 40);
		zx_gpon_set_state_id(g, 0xff, ZX_GPON_O1_INITIAL);
		dev_info(g->dev, "Stage3D: lab TX disarmed; all 4 TX kill locks ON\n");
		return count;
	}

	if (!g->onu_sn_set) {
		if (zx_gpon_parse_sn(onu_sn, g->onu_sn)) {
			dev_err(g->dev, "Stage3D: set valid 12-char onu_sn before arming!\n");
			return -EINVAL;
		}
		g->onu_sn_set = true;
	}

	alarm = readl(g->mac + ZX_GPON_RX_ALARM_STATUS) & 0x3f;
	if (alarm & (ZX_GPON_ALARM0_BIT | ZX_GPON_ALARM1_BIT)) {
		dev_err(g->dev, "Stage3D: refusing arm with LOS/LOF alarm=0x%02x\n", alarm);
		return -EAGAIN;
	}

	ret = gn25l95_set_lab_tx(true);
	if (ret) {
		dev_err(g->dev, "Stage3D: gn25l95_set_lab_tx(1) refused: %d\n", ret);
		return ret;
	}

	/* Load SN + overhead + set O2 (or O3 if overhead already captured) */
	zx_gpon_load_sn(g);
	if (g->has_overhead) {
		u8 t3 = g->ext_t3_sync ? g->ext_t3_sync : 0x77;

		zx_gpon_apply_preamble(g, t3);
		writel(g->ovh_pre_eqd, g->mac + ZX_GPON_PRE_EQD);
		zx_gpon_set_state_id(g, 0xff, ZX_GPON_O3_SERIAL_NUM);
	} else {
		zx_gpon_set_state_id(g, 0xff, ZX_GPON_O2_STANDBY);
	}

	/* Unlock hardware burst-only TX path (verified Stage 3D sequence):
	 * 1. Clear ZX_PON_MODE_CFG (0x92040018) bit 8 (left set by U-Boot; stock plat_128s writes 0).
	 * 2. Deassert active-HIGH hard TX_DISABLE (gpio3.2 LOW).
	 * 3. Enable opt_68 TX power, MAC RX/TX/UBWT, TxPloRdReq, and GPON SerDes TX EQ.
	 */
	{
		void __iomem *mux = ioremap(ZX_PON_GLB_MUX_BASE, ZX_PON_GLB_MUX_SIZE);

		if (mux) {
			u32 m = readl(mux + ZX_PON_MODE_CFG);

			if (m & BIT(8))
				writel(m & ~BIT(8), mux + ZX_PON_MODE_CFG);
			iounmap(mux);
		}
	}
	if (g->gpio3)
		writel(ZX_GPIO3_OP_TXPOWER_BIT, g->gpio3 + ZX_GPIO_CLEAR);
	opt = readl(g->glb + ZX_PON_OPT_POWER_CFG);
	writel((opt | ZX_PON_OPT_POWER_EN_BIT | BIT(1) | BIT(15)) & ~ZX_PON_OPT_POWER_OFF_BIT,
	       g->glb + ZX_PON_OPT_POWER_CFG);
	{
		u32 r, r0, r4;

		r = readl(g->mac + ZX_GPON_RX_PSA_CFG);
		writel(r | BIT(0), g->mac + ZX_GPON_RX_PSA_CFG);
		r = readl(g->mac + ZX_GPON_OMCI_PORT_CFG);
		writel(r | BIT(0), g->mac + ZX_GPON_OMCI_PORT_CFG);
		r = readl(g->mac + ZX_GPON_UBWT_START_CHECK);
		writel(r | BIT(4) | 0x0fu, g->mac + ZX_GPON_UBWT_START_CHECK);
		r = readl(g->mac + 0x18064);
		writel(r & ~0x3u, g->mac + 0x18064);
		writel(1u, g->mac + ZX_GPON_TX_PLO_RD_REQ);

		r0 = readl(g->serdes + 0x00);
		writel((r0 & ~0x000e0000u) | 0x00080000u | BIT(31), g->serdes + 0x00);
		r4 = readl(g->serdes + 0x04);
		writel((r4 & ~0x0000780fu) | 0x0000180au, g->serdes + 0x04);

		r = readl(g->mac + ZX_GPON_TX_CFG_E8);
		writel((r & ~0x0000ffffu) | 0x00001101u, g->mac + ZX_GPON_TX_CFG_E8);
		r = readl(g->mac + ZX_GPON_TX_CFG_FC);
		writel((r & ~0x0000007fu) | 0x00000001u, g->mac + ZX_GPON_TX_CFG_FC);
		laser = readl(g->mac + ZX_GPON_LASER_CTRL);
		writel(laser & ~ZX_GPON_LASER_FORCE_CLOSE_BIT, g->mac + ZX_GPON_LASER_CTRL);
		r = readl(g->mac + ZX_GPON_TX_CFG_04);
		writel(r | BIT(0), g->mac + ZX_GPON_TX_CFG_04);
		r = readl(g->mac + ZX_GPON_TX_CFG_0C);
		writel(r | BIT(0), g->mac + ZX_GPON_TX_CFG_0C);
		r = readl(g->mac + ZX_GPON_TX_CFG_F4);
		writel(r | BIT(0), g->mac + ZX_GPON_TX_CFG_F4);
	}

	g->allow_lab_tx = true;
	g->tx_kill_applied = false;
	dev_warn(g->dev, "Stage3D: LAB TX ARMED (burst-only, state=%s; keep 20dB attenuator inline!)\n",
		 zx_gpon_onu_state_name(readl(g->mac + ZX_GPON_ONU_STATE_ID) & 0x7));
	return count;
}
static DEVICE_ATTR_WO(lab_tx_arm);

static ssize_t regs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct zx_gpon_rx *g = dev_get_drvdata(dev);
	void __iomem *mux = ioremap(ZX_PON_GLB_MUX_BASE, ZX_PON_GLB_MUX_SIZE);
	void __iomem *top = ioremap(ZX_PON_TOP_BASE, 0x10);
	void __iomem *crm = ioremap(ZX_TOP_CRM_BASE, ZX_TOP_CRM_SIZE);
	void __iomem *sc = ioremap(ZX_SYS_CTRL_BASE, ZX_SYS_CTRL_SIZE);
	u32 pon_rst = 0, pon_mode = 0, pon_clk = 0, sc10 = 0;
	u32 c08 = 0, c0c = 0, c50 = 0, c54 = 0;
	u32 c10 = g->crm_clk_ctrl, c2c = g->crm_rst_ctrl, c58 = g->crm_pll_ctrl;

	if (top) {
		pon_rst = readl(top + ZX_PON_GLB_RST_REG);
		iounmap(top);
	}
	if (mux) {
		pon_mode = readl(mux + ZX_PON_MODE_CFG);
		pon_clk = readl(mux + ZX_PON_PORT_CLK_EN);
		iounmap(mux);
	}
	if (crm) {
		c08 = readl(crm + ZX_TOP_CRM_BLK_RST);
		c0c = readl(crm + ZX_TOP_CRM_PON_CLK_GATE);
		c10 = readl(crm + ZX_TOP_CRM_PON_CLK_CTRL);
		c2c = readl(crm + ZX_TOP_CRM_PON_RST_CTRL);
		c50 = readl(crm + ZX_TOP_CRM_PON_PLL_50);
		c54 = readl(crm + ZX_TOP_CRM_PON_PLL_54);
		c58 = readl(crm + ZX_TOP_CRM_PON_PLL_CTRL);
		iounmap(crm);
	}
	if (sc) {
		sc10 = readl(sc + ZX_SYS_CTRL_10);
		iounmap(sc);
	}

	return sysfs_emit(buf,
		"top_crm_08=0x%08x top_crm_0c=0x%08x top_crm_10=0x%08x top_crm_2c=0x%08x\n"
		"top_crm_50=0x%08x top_crm_54=0x%08x top_crm_58=0x%08x sys_ctrl_10=0x%08x\n"
		"pon_glb_rst=0x%08x pon_mode_18=0x%08x pon_clk_1c=0x%08x\n"
		"pon_top_istat=0x%08x pon_top_imask=0x%08x opt_pwr_cfg=0x%08x\n"
		"int_stat=0x%08x int_mask=0x%08x last_int_stat=0x%08x\n"
		"rx_psa_cfg=0x%08x rx_cfg_18=0x%08x rx_alarm=0x%08x rx_fec_ctrl=0x%08x\n"
		"rx_cfg_20=0x%08x rx_ploam_cfg=0x%08x rx_sf_cnt=0x%08x\n"
		"ploam_fifo_st=0x%08x ploam_cpu_cnt=0x%08x onu_state_id=0x%08x laser_ctrl=0x%08x\n",
		c08, c0c, c10, c2c,
		c50, c54, c58, sc10,
		pon_rst, pon_mode, pon_clk,
		readl(g->glb + ZX_PON_TOP_INT_STATUS),
		readl(g->glb + ZX_PON_TOP_INT_MASK),
		readl(g->glb + ZX_PON_OPT_POWER_CFG),
		readl(g->mac + ZX_GPON_INT_STATUS),
		readl(g->mac + ZX_GPON_INT_MASK),
		g->last_int_stat,
		readl(g->mac + ZX_GPON_RX_PSA_CFG),
		readl(g->mac + 0x04018),
		readl(g->mac + ZX_GPON_RX_ALARM_STATUS),
		readl(g->mac + ZX_GPON_RX_FEC_CTRL),
		readl(g->mac + 0x04020),
		readl(g->mac + ZX_GPON_RX_PLOAM_CFG),
		readl(g->mac + ZX_GPON_RX_SF_CNT),
		readl(g->mac + ZX_GPON_PLOAM_FIFO_ST),
		readl(g->mac + ZX_GPON_PLOAM_CPU_CNT),
		readl(g->mac + ZX_GPON_ONU_STATE_ID),
		readl(g->mac + ZX_GPON_LASER_CTRL));
}
static DEVICE_ATTR_RO(regs);

/* Read-only snapshot of Stage 3C ranging/EqD/OMCC/burst/T-CONT registers */
static ssize_t stage3c_regs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct zx_gpon_rx *g = dev_get_drvdata(dev);
	u32 omci_cfg = readl(g->mac + ZX_GPON_OMCI_PORT_CFG);
	void __iomem *mux = ioremap(ZX_PON_GLB_MUX_BASE, ZX_PON_GLB_MUX_SIZE);
	u32 opt_24 = 0;

	if (mux) {
		opt_24 = readl(mux + 0x24);
		iounmap(mux);
	}

	return sysfs_emit(buf,
		"rsp_time=%u eqd=%u pre_eqd=%u rand_dly=%u rand_en=%u\n"
		"omci_port_id=%u omci_drop=%u gem_eth_len=0x%08x gem_omci_len=0x%08x\n"
		"tx_preamble=0x%02x:%08x tx_delim=len=%u,pat=0x%06x tx_ploam_free=0x%08x\n"
		"static_tcont=0x%08x sn_cfg=0x%08x:0x%08x\n"
		"alloc_rcv=%u alloc_crc_err=%u alloc_cfg_err=%u alloc_miss=%u alloc_distx=%u alloc_full=%u\n"
		"tx_burst=%u tcnt_bw=%u burst_eop_err=%u tx_gem=%u tx_gem_bytes=%u rx_eth_ok=%u rx_eth_fcs=%u rx_omci_ok=%u\n"
		"tx_c00=0x%08x tx_c04=0x%08x tx_c08=0x%08x tx_c0c=0x%08x tx_e4=0x%08x tx_e8=0x%08x tx_f4=0x%08x tx_fc=0x%08x\n"
		"m_14004=0x%08x m_14008=0x%08x m_14018=0x%08x m_1401c=0x%08x m_14124=0x%08x opt_68=0x%08x opt_24=0x%08x rx_10000=0x%08x\n"
		"m_14118=0x%08x m_1411c=0x%08x m_14120=0x%08x m_1407c=0x%08x m_14080=0x%08x m_140cc=0x%08x m_14180=0x%08x\n"
		"m_14000=0x%08x m_1400c=0x%08x m_14020=0x%08x m_18060=0x%08x m_18064=0x%08x m_18068=0x%08x m_180dc=0x%08x m_180e0=0x%08x\n"
		"bwmap0=%08x %08x %08x %08x %08x %08x %08x %08x\n",
		readl(g->mac + ZX_GPON_RESPONSE_TIME) & 0x3fff,
		readl(g->mac + ZX_GPON_RX_EQD) & 0xffffff,
		readl(g->mac + ZX_GPON_PRE_EQD) & 0xffffff,
		readl(g->mac + ZX_GPON_TX_RAND_DELAY_VAL) & 0xff,
		readl(g->mac + ZX_GPON_TX_RAND_DELAY_EN) & 0x1,
		(u32)((omci_cfg & ZX_GPON_OMCI_PORT_ID_MASK) >> 20),
		!!(omci_cfg & ZX_GPON_OMCI_DROP_BIT),
		readl(g->mac + ZX_GPON_GEM_ETH_FRAME_LEN),
		readl(g->mac + ZX_GPON_GEM_OMCI_FRAME_LEN),
		readl(g->mac + ZX_GPON_TX_PREAMBLE_W1) & 0xff,
		readl(g->mac + ZX_GPON_TX_PREAMBLE_W0) & 0x3ffffff,
		readl(g->mac + ZX_GPON_TX_DELIM_LEN) & 0x3,
		readl(g->mac + ZX_GPON_TX_DELIM_PAT) & 0xffffff,
		readl(g->mac + ZX_GPON_TX_PLOAM_FREE),
		readl(g->mac + ZX_GPON_STATIC_TCONT),
		readl(g->mac + ZX_GPON_SERIAL_NUM_W0),
		readl(g->mac + ZX_GPON_SERIAL_NUM_W1),
		readl(g->mac + ZX_GPON_ALLOC_RCV_CNT),
		readl(g->mac + ZX_GPON_ALLOC_CRC_ERR_CNT),
		readl(g->mac + ZX_GPON_ALLOC_CFG_ERR_CNT),
		readl(g->mac + ZX_GPON_ALLOC_MISS_CNT),
		readl(g->mac + ZX_GPON_ALLOC_DISTX_CNT),
		readl(g->mac + ZX_GPON_ALLOC_FULL_CNT),
		readl(g->mac + ZX_GPON_UGTC_TX_BURST_CNT) & 0xffff,
		readl(g->mac + ZX_GPON_TCNT_ALLOC_BW_CNT) & 0xffff,
		readl(g->mac + ZX_GPON_BURST_EOP_ERR_CNT) & 0x1,
		readl(g->mac + ZX_GPON_TX_GEM_FRAMES_CNT),
		readl(g->mac + ZX_GPON_TX_GEM_BYTES_CNT),
		readl(g->mac + ZX_GPON_RX_ETH_OK_CNT),
		readl(g->mac + ZX_GPON_RX_ETH_FCS_ERR_CNT),
		readl(g->mac + ZX_GPON_RX_OMCI_OK_CNT),
		readl(g->mac + ZX_GPON_LASER_CTRL),
		readl(g->mac + ZX_GPON_TX_CFG_04),
		readl(g->mac + 0x18008),
		readl(g->mac + ZX_GPON_TX_CFG_0C),
		readl(g->mac + ZX_GPON_TX_PLO_RD_REQ),
		readl(g->mac + ZX_GPON_TX_CFG_E8),
		readl(g->mac + ZX_GPON_TX_CFG_F4),
		readl(g->mac + ZX_GPON_TX_CFG_FC),
		readl(g->mac + 0x14004),
		readl(g->mac + 0x14008),
		readl(g->mac + 0x14018),
		readl(g->mac + 0x1401c),
		readl(g->mac + 0x14124),
		readl(g->glb + ZX_PON_OPT_POWER_CFG),
		opt_24,
		omci_cfg,
		readl(g->mac + 0x14118),
		readl(g->mac + 0x1411c),
		readl(g->mac + 0x14120),
		readl(g->mac + 0x1407c),
		readl(g->mac + 0x14080),
		readl(g->mac + 0x140cc),
		readl(g->mac + ZX_GPON_BWMAP_TCONT_MAP0),
		readl(g->mac + 0x14000),
		readl(g->mac + 0x1400c),
		readl(g->mac + 0x14020),
		readl(g->mac + 0x18060),
		readl(g->mac + 0x18064),
		readl(g->mac + 0x18068),
		readl(g->mac + 0x180dc),
		readl(g->mac + 0x180e0),
		readl(g->mac + 0x14400),
		readl(g->mac + 0x14404),
		readl(g->mac + 0x14408),
		readl(g->mac + 0x1440c),
		readl(g->mac + 0x14410),
		readl(g->mac + 0x14414),
		readl(g->mac + 0x14418),
		readl(g->mac + 0x1441c));
}
static DEVICE_ATTR_RO(stage3c_regs);

static ssize_t ploam_fifo_raw_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct zx_gpon_rx *g = dev_get_drvdata(dev);
	u32 st = readl(g->mac + ZX_GPON_PLOAM_FIFO_ST);
	u32 w0 = readl(g->mac + ZX_GPON_PLOAM_MSG_W0);
	u32 w1 = readl(g->mac + ZX_GPON_PLOAM_MSG_W1);
	u32 w2 = readl(g->mac + ZX_GPON_PLOAM_MSG_W2);

	return sysfs_emit(buf, "ready=%u st=0x%08x %08x %08x %08x\n",
			  !!(st & ZX_GPON_PLOAM_FIFO_READY), st, w0, w1, w2);
}
static DEVICE_ATTR_RO(ploam_fifo_raw);

static ssize_t ploam_log_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct zx_gpon_rx *g = dev_get_drvdata(dev);
	struct zx_ploam_entry *snap;
	unsigned long flags;
	u32 count, start, i;
	u64 total, dropped;
	int len = 0;

	snap = kmalloc_array(ZX_PLOAM_RING_SIZE, sizeof(*snap), GFP_KERNEL);
	if (!snap)
		return -ENOMEM;

	spin_lock_irqsave(&g->lock, flags);
	count = g->ring_count;
	start = (g->ring_head + ZX_PLOAM_RING_SIZE - count) % ZX_PLOAM_RING_SIZE;
	total = g->ploam_seq;
	dropped = g->ploam_dropped;
	for (i = 0; i < count; i++)
		snap[i] = g->ring[(start + i) % ZX_PLOAM_RING_SIZE];
	spin_unlock_irqrestore(&g->lock, flags);

	len += sysfs_emit_at(buf, len, "captured=%llu buffered=%u dropped=%llu\n",
			     total, count, dropped);
	for (i = 0; i < count && len < PAGE_SIZE - 96; i++) {
		const struct zx_ploam_entry *e = &snap[i];

		len += sysfs_emit_at(buf, len,
			"%llu %lld onu=%u id=0x%02x(%s) %*phN\n",
			e->seq, e->ts_ms, e->onu_id, e->msg_id,
			gpon_ds_ploam_name(e->msg_id), 10, e->data);
	}
	kfree(snap);
	return len;
}
static DEVICE_ATTR_RO(ploam_log);

static ssize_t clear_ploam_log_store(struct device *dev, struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct zx_gpon_rx *g = dev_get_drvdata(dev);
	unsigned long flags, v;

	if (kstrtoul(buf, 0, &v) || v != 1)
		return -EINVAL;

	spin_lock_irqsave(&g->lock, flags);
	g->ring_head = 0;
	g->ring_count = 0;
	g->ploam_dropped = 0;
	spin_unlock_irqrestore(&g->lock, flags);
	return count;
}
static DEVICE_ATTR_WO(clear_ploam_log);
static struct attribute *zx_gpon_rx_attrs[] = {
	&dev_attr_summary.attr,
	&dev_attr_serdes.attr,
	&dev_attr_serdes_err_reset.attr,
	&dev_attr_tx_kill.attr,
	&dev_attr_lab_tx_arm.attr,
	&dev_attr_regs.attr,
	&dev_attr_stage3c_regs.attr,
	&dev_attr_ploam_fifo_raw.attr,
	&dev_attr_ploam_log.attr,
	&dev_attr_clear_ploam_log.attr,
	NULL,
};
ATTRIBUTE_GROUPS(zx_gpon_rx);

static int zx_gpon_rx_probe(struct platform_device *pdev)
{
	struct zx_gpon_rx *g;
	void __iomem *crm;
	int irq, ret;
	u32 mask;

	g = devm_kzalloc(&pdev->dev, sizeof(*g), GFP_KERNEL);
	if (!g)
		return -ENOMEM;

	g->dev = &pdev->dev;
	g->irq = -1;
	g->allow_lab_tx = false; /* Always locked OFF on probe */
	spin_lock_init(&g->lock);
	INIT_DELAYED_WORK(&g->poll_work, zx_gpon_poll_fn);
	INIT_WORK(&g->ploam_work, zx_gpon_ploam_work_fn);
	if (!zx_gpon_parse_sn(onu_sn, g->onu_sn))
		g->onu_sn_set = true;

	crm = ioremap(ZX_TOP_CRM_BASE, ZX_TOP_CRM_SIZE);
	if (crm) {
		g->crm_clk_ctrl = readl(crm + ZX_TOP_CRM_PON_CLK_CTRL);
		g->crm_rst_ctrl = readl(crm + ZX_TOP_CRM_PON_RST_CTRL);
		g->crm_pll_ctrl = readl(crm + ZX_TOP_CRM_PON_PLL_CTRL);
		iounmap(crm);
	}

	g->glb = devm_ioremap(&pdev->dev, ZX_PON_GLB_BASE, ZX_PON_GLB_SIZE);
	g->mac = devm_ioremap(&pdev->dev, ZX_GPON_MAC_BASE, ZX_GPON_MAC_SIZE);
	g->serdes = devm_ioremap(&pdev->dev, ZX_SERDES_BASE, ZX_SERDES_SIZE);
	g->gpio3 = devm_ioremap(&pdev->dev, ZX_GPIO3_BASE, ZX_GPIO3_SIZE);
	if (!g->glb || !g->mac || !g->serdes)
		return -ENOMEM;

	if (enforce_tx_kill)
		zx_gpon_lock_tx_off(g);

	if (serdes_temp_comp)
		zx_gpon_apply_temp_comp(g);

	if (rx_init)
		zx_gpon_rx_mac_init(g);

	platform_set_drvdata(pdev, g);

	irq = platform_get_irq_optional(pdev, 0);
	if (irq > 0 && rx_init) {
		ret = devm_request_irq(&pdev->dev, irq, zx_gpon_rx_irq,
				       IRQF_SHARED, "zx279128s-gpon-rx", g);
		if (ret) {
			dev_warn(&pdev->dev, "IRQ %d request failed (%d), falling back to polling\n",
				 irq, ret);
		} else {
			g->irq = irq;
			mask = readl(g->mac + ZX_GPON_INT_MASK);
			mask |= 0x1ff;
			mask &= ~ZX_GPON_INT_RX_ENABLE_MASK;
			writel(mask, g->mac + ZX_GPON_INT_MASK);

			mask = readl(g->glb + ZX_PON_TOP_INT_MASK);
			mask &= ~ZX_PON_TOP_IRQ_GMAC;
			writel(mask, g->glb + ZX_PON_TOP_INT_MASK);
		}
	}

	if (g->irq < 0 && poll_ms) {
		g->polling = true;
		schedule_delayed_work(&g->poll_work, msecs_to_jiffies(poll_ms));
	}

	if (enforce_tx_kill)
		zx_gpon_lock_tx_off(g);

	ret = zx_gpon_net_init(g);
	if (ret)
		dev_warn(&pdev->dev, "pon0/omci0 skeleton init failed (%d)\n", ret);

	ret = zx_gpon_genl_init(g);
	if (ret)
		dev_warn(&pdev->dev, "xpon genl registration failed (%d)\n", ret);

	dev_info(&pdev->dev,
		 "ZX279128S GPON RX+genl ready (crm_2c=0x%08x pll=%u rx_ready=%u "
		 "rx_init=%u irq=%d poll_ms=%u opt_off=%u tx_close=%u onu_state=%s)\n",
		 g->crm_rst_ctrl,
		 !!(readl(g->serdes + ZX_SERDES_PLL_STATUS) & ZX_SERDES_PLL_LOCK_BIT),
		 !!(readl(g->serdes + ZX_SERDES_RX_STATUS) & ZX_SERDES_RX_READY_BIT),
		 g->rx_init_applied ? 1 : 0,
		 g->irq,
		 g->polling ? poll_ms : 0,
		 !!(readl(g->glb + ZX_PON_OPT_POWER_CFG) & ZX_PON_OPT_POWER_OFF_BIT),
		 !!(readl(g->mac + ZX_GPON_LASER_CTRL) & ZX_GPON_LASER_FORCE_CLOSE_BIT),
		 zx_gpon_onu_state_name(readl(g->mac + ZX_GPON_ONU_STATE_ID) & 0x7));
	return 0;
}

static void zx_gpon_rx_remove(struct platform_device *pdev)
{
	struct zx_gpon_rx *g = platform_get_drvdata(pdev);
	u32 mask;

	zx_gpon_lock_tx_off(g);
	zx_gpon_genl_exit();
	zx_gpon_net_exit(g);

	g->polling = false;
	cancel_delayed_work_sync(&g->poll_work);
	cancel_work_sync(&g->ploam_work);

	if (g->irq > 0) {
		mask = readl(g->glb + ZX_PON_TOP_INT_MASK);
		mask |= ZX_PON_TOP_IRQ_GMAC;
		writel(mask, g->glb + ZX_PON_TOP_INT_MASK);

		mask = readl(g->mac + ZX_GPON_INT_MASK);
		mask |= 0x1ff;
		writel(mask, g->mac + ZX_GPON_INT_MASK);
	}
}

static const struct of_device_id zx_gpon_rx_of_match[] = {
	{ .compatible = "zte,zx279128s-gpon-rx" },
	{ }
};
MODULE_DEVICE_TABLE(of, zx_gpon_rx_of_match);

static struct platform_driver zx_gpon_rx_driver = {
	.probe = zx_gpon_rx_probe,
	.remove = zx_gpon_rx_remove,
	.driver = {
		.name = "zx279128s-gpon-rx",
		.of_match_table = zx_gpon_rx_of_match,
		.dev_groups = zx_gpon_rx_groups,
	},
};

static int __init zx_gpon_rx_init(void)
{
	struct device_node *np;
	int ret;

	ret = platform_driver_register(&zx_gpon_rx_driver);
	if (ret)
		return ret;

	np = of_find_compatible_node(NULL, NULL, "zte,zx279128s-gpon-rx");
	if (np) {
		of_node_put(np);
		return 0;
	}

	gpon_pdev = platform_device_register_simple("zx279128s-gpon-rx", -1, NULL, 0);
	if (IS_ERR(gpon_pdev)) {
		platform_driver_unregister(&zx_gpon_rx_driver);
		return PTR_ERR(gpon_pdev);
	}
	return 0;
}

static void __exit zx_gpon_rx_exit(void)
{
	if (gpon_pdev)
		platform_device_unregister(gpon_pdev);
	platform_driver_unregister(&zx_gpon_rx_driver);
}

module_init(zx_gpon_rx_init);
module_exit(zx_gpon_rx_exit);

MODULE_DESCRIPTION("Clean-room ZX279128S GPON RX + xpon Generic Netlink driver");
MODULE_LICENSE("GPL");
