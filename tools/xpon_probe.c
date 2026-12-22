// SPDX-License-Identifier: GPL-2.0-only
/* Minimal userspace probe for the "xpon" Generic Netlink v1 family. */
#include <errno.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int nl_append(unsigned char *buf, int off, uint16_t type, const void *val, uint16_t len)
{
	struct nlattr *na = (struct nlattr *)(buf + off);
	na->nla_len = NLA_HDRLEN + len;
	na->nla_type = type;
	if (len)
		memcpy(buf + off + NLA_HDRLEN, val, len);
	return off + NLA_ALIGN(na->nla_len);
}

static int nl_xfer(int fd, uint16_t fam, uint8_t cmd, uint8_t ver, uint16_t flags,
		   const unsigned char *attrs, int alen, unsigned char *rx, int rxsz)
{
	unsigned char tx[512];
	struct nlmsghdr *nlh = (struct nlmsghdr *)tx;
	struct genlmsghdr *gh = (struct genlmsghdr *)(tx + NLMSG_HDRLEN);
	struct sockaddr_nl dst = { .nl_family = AF_NETLINK };

	memset(tx, 0, sizeof(tx));
	gh->cmd = cmd;
	gh->version = ver;
	if (alen)
		memcpy(tx + NLMSG_HDRLEN + GENL_HDRLEN, attrs, alen);
	nlh->nlmsg_len = NLMSG_HDRLEN + GENL_HDRLEN + alen;
	nlh->nlmsg_type = fam;
	nlh->nlmsg_flags = NLM_F_REQUEST | flags;
	nlh->nlmsg_seq = 1;

	if (sendto(fd, tx, nlh->nlmsg_len, 0, (struct sockaddr *)&dst, sizeof(dst)) < 0)
		return -errno;
	return recv(fd, rx, rxsz, 0);
}

static void dump_attrs(const unsigned char *p, int len, const char *prefix, int depth)
{
	static const char *const line_names[] = {
		"", "configured_mode", "active_mode", "mode_pending", "lifecycle",
		"last_start_error", "optical_signal", "rx_active", "phy_ready",
		"xgtc_sync", "pcs_sync", "pcs_profile_valid", "pcs_profile"
	};
	static const char *const fe_names[] = {
		"", "error", "calibration", "tx_gate_enabled",
		"temp_8472", "vcc_8472", "tx_bias_8472", "tx_pwr_8472", "rx_pwr_8472"
	};
	static const char *const reg_names[] = {
		"", "onu_state", "onu_id_valid", "onu_id", "mpcp_state",
		"llid_valid", "llid", "upstream_tx_armed", "serial_configured", "reg_id_configured"
	};
	static const char *const dp_names[] = { "", "data_path_configured", "service_ready" };
	static const char *const cnt_names[] = {
		"", "rx_start_count", "xgtc_rx", "upstream_bursts_tx", "ploamd_rx",
		"ploamu_tx", "xgem_rx", "xgem_tx", "discovery_gates", "reg_req",
		"reg_msg", "reg_ack", "reg_nack", "mpcp_to", "mac_errors", "sync_losses"
	};

	while (len >= NLA_HDRLEN) {
		const struct nlattr *na = (const struct nlattr *)p;
		int t = na->nla_type & NLA_TYPE_MASK;
		int dlen = na->nla_len - NLA_HDRLEN;
		const unsigned char *v = p + NLA_HDRLEN;

		if (na->nla_len < NLA_HDRLEN || na->nla_len > len)
			break;
		if (depth == 0 && (t >= 4 && t <= 8)) {
			const char *grp = (t == 4) ? "line" : (t == 5) ? "frontend" :
					  (t == 6) ? "registration" : (t == 7) ? "datapath" : "counters";
			printf("[%s]\n", grp);
			dump_attrs(v, dlen, grp, 1);
		} else {
			const char *nm = "?";
			if (depth == 1) {
				if (!strcmp(prefix, "line") && t < 13) nm = line_names[t];
				else if (!strcmp(prefix, "frontend") && t < 9) nm = fe_names[t];
				else if (!strcmp(prefix, "registration") && t < 10) nm = reg_names[t];
				else if (!strcmp(prefix, "datapath") && t < 3) nm = dp_names[t];
				else if (!strcmp(prefix, "counters") && t < 16) nm = cnt_names[t];
			}
			if (dlen == 1) printf("  %s: %u\n", nm, *(const uint8_t *)v);
			else if (dlen == 4 && !strcmp(nm, "temp_8472")) {
				int32_t sv = *(const int32_t *)v;
				printf("  %s: %d (%.2f C)\n", nm, sv, (double)sv / 256.0);
			} else if (dlen == 4 && !strcmp(nm, "vcc_8472")) {
				uint32_t uv = *(const uint32_t *)v;
				printf("  %s: %u (%.4f V)\n", nm, uv, (double)uv * 0.0001);
			} else if (dlen == 4 && (!strcmp(nm, "error") || !strcmp(nm, "last_start_error"))) {
				printf("  %s: %d\n", nm, *(const int32_t *)v);
			} else if (dlen == 4) printf("  %s: %u\n", nm, *(const uint32_t *)v);
			else if (dlen == 8) printf("  %s: %llu\n", nm, (unsigned long long)*(const uint64_t *)v);
			else printf("  %s: %.*s\n", nm, dlen, (const char *)v);
		}
		p += NLA_ALIGN(na->nla_len);
		len -= NLA_ALIGN(na->nla_len);
	}
}

int main(int argc, char **argv)
{
	int fd, n, alen;
	unsigned char attrs[64], rx[4096];
	uint16_t fam_id = 0;
	uint32_t ifidx = (argc > 1) ? (uint32_t)strtoul(argv[1], NULL, 0) : 0;
	uint8_t mode;
	struct nlmsghdr *nlh;
	struct nlattr *na;
	int rem;

	fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_GENERIC);
	if (fd < 0) { perror("socket"); return 1; }

	/* 1. Resolve "xpon" family ID */
	alen = nl_append(attrs, 0, CTRL_ATTR_FAMILY_NAME, "xpon", 5);
	n = nl_xfer(fd, GENL_ID_CTRL, CTRL_CMD_GETFAMILY, 2, 0, attrs, alen, rx, sizeof(rx));
	if (n <= 0) { printf("GETFAMILY failed: %d\n", n); return 1; }
	nlh = (struct nlmsghdr *)rx;
	if (nlh->nlmsg_type == NLMSG_ERROR) {
		printf("GETFAMILY err=%d\n", ((struct nlmsgerr *)NLMSG_DATA(nlh))->error);
		return 1;
	}
	na = (struct nlattr *)(rx + NLMSG_HDRLEN + GENL_HDRLEN);
	rem = nlh->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;
	while (rem >= NLA_HDRLEN && na->nla_len >= NLA_HDRLEN && na->nla_len <= rem) {
		if ((na->nla_type & NLA_TYPE_MASK) == CTRL_ATTR_FAMILY_ID)
			fam_id = *(uint16_t *)((unsigned char *)na + NLA_HDRLEN);
		rem -= NLA_ALIGN(na->nla_len);
		na = (struct nlattr *)((unsigned char *)na + NLA_ALIGN(na->nla_len));
	}
	printf("xpon family_id=%u\n", fam_id);
	if (!fam_id) return 1;

	/* 2. GET_LINE(ifindex=0) */
	alen = nl_append(attrs, 0, 1, &ifidx, 4);
	n = nl_xfer(fd, fam_id, 1, 1, 0, attrs, alen, rx, sizeof(rx));
	nlh = (struct nlmsghdr *)rx;
	printf("GET_LINE type=%u len=%u\n", nlh->nlmsg_type, nlh->nlmsg_len);
	na = (struct nlattr *)(rx + NLMSG_HDRLEN + GENL_HDRLEN);
	rem = nlh->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN;
	while (rem >= NLA_HDRLEN && na->nla_len >= NLA_HDRLEN && na->nla_len <= rem) {
		int t = na->nla_type & NLA_TYPE_MASK;
		if (t == 1) printf("  ifindex=%u\n", *(uint32_t *)((unsigned char *)na + NLA_HDRLEN));
		if (t == 2) printf("  mode=%u\n", *(uint8_t *)((unsigned char *)na + NLA_HDRLEN));
		if (t == 3) printf("  active_mode=%u\n", *(uint8_t *)((unsigned char *)na + NLA_HDRLEN));
		rem -= NLA_ALIGN(na->nla_len);
		na = (struct nlattr *)((unsigned char *)na + NLA_ALIGN(na->nla_len));
	}

	/* 3. SET_LINE(mode=2 XG-PON -> expect -EOPNOTSUPP=-95, mode=1 GPON -> 0) */
	mode = 2;
	alen = nl_append(attrs, 0, 1, &ifidx, 4);
	alen = nl_append(attrs, alen, 2, &mode, 1);
	n = nl_xfer(fd, fam_id, 2, 1, NLM_F_ACK, attrs, alen, rx, sizeof(rx));
	printf("SET_LINE(mode=2) ack_err=%d\n", ((struct nlmsgerr *)NLMSG_DATA((struct nlmsghdr *)rx))->error);

	mode = 1;
	alen = nl_append(attrs, 0, 1, &ifidx, 4);
	alen = nl_append(attrs, alen, 2, &mode, 1);
	n = nl_xfer(fd, fam_id, 2, 1, NLM_F_ACK, attrs, alen, rx, sizeof(rx));
	printf("SET_LINE(mode=1) ack_err=%d\n", ((struct nlmsgerr *)NLMSG_DATA((struct nlmsghdr *)rx))->error);

	/* 4. GET_STATUS(ifindex=0) */
	alen = nl_append(attrs, 0, 1, &ifidx, 4);
	n = nl_xfer(fd, fam_id, 3, 1, 0, attrs, alen, rx, sizeof(rx));
	nlh = (struct nlmsghdr *)rx;
	if (nlh->nlmsg_type == NLMSG_ERROR) {
		printf("GET_STATUS err=%d\n", ((struct nlmsgerr *)NLMSG_DATA(nlh))->error);
		return 1;
	}
	printf("GET_STATUS:\n");
	dump_attrs(rx + NLMSG_HDRLEN + GENL_HDRLEN, nlh->nlmsg_len - NLMSG_HDRLEN - GENL_HDRLEN, "", 0);
	close(fd);
	return 0;
}
