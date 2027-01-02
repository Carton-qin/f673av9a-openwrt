// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minimal resident baseline OMCI responder daemon for ZX279128S OpenWrt.
 * - Listens on omci0 (AF_PACKET) and answers G.988 baseline OMCI frames
 * - Reads runtime GPON SN from zx279128s_gpon_rx module parameter (never logs it)
 * - Reports real GN25L95 RX/TX optical levels on ANI-G (ME 0x0107, 0.002 dBm)
 * - Programs /sys/class/net/pon0/xpon/{data_path,service_ready} on GEM creation
 */
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <math.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <syslog.h>
#include <unistd.h>

#define OMCI_LEN 48
#define DATA_PATH_SYSFS "/sys/class/net/pon0/xpon/data_path"
#define SERVICE_READY_SYSFS "/sys/class/net/pon0/xpon/service_ready"
#define SN_PARAM_SYSFS "/sys/module/zx279128s_gpon_rx/parameters/onu_sn"
#define DDM_SUMMARY_SYSFS "/sys/bus/i2c/devices/0-0050/ddm_summary"

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint32_t omci_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i] << 24;
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x80000000u) ? ((crc << 1) ^ 0x04c11db7u) : (crc << 1);
    }
    return crc ^ 0xffffffffu;
}

static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (v >> 24) & 0xff;
    p[1] = (v >> 16) & 0xff;
    p[2] = (v >> 8) & 0xff;
    p[3] = v & 0xff;
}

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (v >> 8) & 0xff;
    p[1] = v & 0xff;
}

static uint16_t get_be16(const uint8_t *p) {
    return ((uint16_t)p[0] << 8) | p[1];
}

static int sysfs_write(const char *path, const char *val) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    ssize_t len = (ssize_t)strlen(val);
    ssize_t w = write(fd, val, len);
    close(fd);
    return (w == len) ? 0 : -1;
}

static int read_runtime_sn(uint8_t sn[8]) {
    char buf[32] = {0};
    int fd = open(SN_PARAM_SYSFS, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n < 12) return -1;
    memcpy(sn, buf, 4);
    for (int i = 0; i < 4; i++) {
        unsigned int b = 0;
        if (sscanf(buf + 4 + i * 2, "%2x", &b) != 1)
            return -1;
        sn[4 + i] = (uint8_t)b;
    }
    return 0;
}

static int16_t power_100nw_to_anig(unsigned int p100nw) {
    double mw, dbm, scaled;
    if (p100nw == 0)
        return (int16_t)(-20000); /* -40.00 dBm floor */
    mw = (double)p100nw * 1e-4;
    dbm = 10.0 * log10(mw);
    scaled = dbm / 0.002;
    if (scaled < -32768.0) scaled = -32768.0;
    if (scaled > 32767.0) scaled = 32767.0;
    return (int16_t)(scaled >= 0.0 ? (scaled + 0.5) : (scaled - 0.5));
}

static int read_ddm_anig(int16_t *rx_anig, int16_t *tx_anig) {
    char buf[256] = {0};
    const char *p;
    unsigned int tx_100nw = 0, rx_100nw = 0;
    int fd = open(DDM_SUMMARY_SYSFS, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    p = strstr(buf, "tx_100nW=");
    if (!p || sscanf(p, "tx_100nW=%u", &tx_100nw) != 1) return -1;
    p = strstr(buf, "rx_100nW=");
    if (!p || sscanf(p, "rx_100nW=%u", &rx_100nw) != 1) return -1;
    *rx_anig = power_100nw_to_anig(rx_100nw);
    *tx_anig = power_100nw_to_anig(tx_100nw);
    return 0;
}

static int build_reply(const uint8_t *req, uint8_t *rsp,
                       uint16_t *data_gem, int *dp_trigger) {
    uint8_t mt_byte = req[2];
    uint8_t mt = mt_byte & 0x1f;
    uint8_t dev_id = req[3];
    uint16_t me_cls = get_be16(req + 4);
    uint16_t me_inst = get_be16(req + 6);
    uint16_t mask;
    uint32_t crc;

    if (dev_id != 0x0a) return 0;
    if (!(mt_byte & 0x40) || (mt_byte & 0x20)) return 0;

    memset(rsp, 0, OMCI_LEN);
    rsp[0] = req[0];
    rsp[1] = req[1];
    rsp[2] = 0x20 | mt;
    rsp[3] = 0x0a;
    rsp[4] = req[4];
    rsp[5] = req[5];
    rsp[6] = req[6];
    rsp[7] = req[7];

    switch (mt) {
    case 0x0f: /* MIB Reset */
        rsp[8] = 0x00;
        *data_gem = 0;
        sysfs_write(DATA_PATH_SYSFS, "clear");
        syslog(LOG_INFO, "OMCI MibReset -> cleared data_path");
        break;
    case 0x0d: /* MIB Upload */
        rsp[8] = 0x00;
        rsp[9] = 0x00;
        break;
    case 0x04: /* Create */
        rsp[8] = 0x00;
        if ((me_cls == 0x010c || me_cls == 0x010a) && me_inst > 0 && me_inst < 0x0fd0) {
            *data_gem = me_inst;
            *dp_trigger = 1;
        }
        break;
    case 0x09: /* Get */
        mask = get_be16(req + 8);
        rsp[8] = 0x00;
        rsp[9] = req[8];
        rsp[10] = req[9];
        if (me_cls == 0x0101 && (mask & 0x8000)) {
            memset(rsp + 11, 0x20, 20);
            memcpy(rsp + 11, "F673AV9a", 8);
        } else if (me_cls == 0x0100) {
            int off = 11;
            uint8_t sn[8];
            if ((mask & 0x8000) && off + 4 <= 40) {
                memcpy(rsp + off, "ZTEG", 4);
                off += 4;
            }
            if ((mask & 0x4000) && off + 14 <= 40) {
                memset(rsp + off, 0x20, 14);
                memcpy(rsp + off, "OpenWrt-V9a", 11);
                off += 14;
            }
            if ((mask & 0x2000) && off + 8 <= 40 && read_runtime_sn(sn) == 0) {
                memcpy(rsp + off, sn, 8);
                off += 8;
            }
        } else if (me_cls == 0x0107) {
            int off = 11;
            int16_t rx_anig = 0, tx_anig = 0;
            if (read_ddm_anig(&rx_anig, &tx_anig) == 0) {
                if ((mask & 0x0040) && off + 2 <= 40) {
                    put_be16(rsp + off, (uint16_t)rx_anig);
                    off += 2;
                }
                if ((mask & 0x0004) && off + 2 <= 40) {
                    put_be16(rsp + off, (uint16_t)tx_anig);
                    off += 2;
                }
            }
        } else if (me_cls == 0x0007) {
            int off = 11;
            if ((mask & 0x8000) && off + 14 <= 40) {
                memset(rsp + off, 0x20, 14);
                memcpy(rsp + off, "6.18.55", 7);
                off += 14;
            }
            if ((mask & 0x4000) && off + 1 <= 40)
                rsp[off++] = (me_inst == 0) ? 1 : 0;
            if ((mask & 0x2000) && off + 1 <= 40)
                rsp[off++] = (me_inst == 0) ? 1 : 0;
            if ((mask & 0x1000) && off + 1 <= 40)
                rsp[off++] = 1;
        }
        break;
    default:
        rsp[8] = 0x00;
        break;
    }

    rsp[40] = 0x00; rsp[41] = 0x00; rsp[42] = 0x00; rsp[43] = 0x28;
    crc = omci_crc32(rsp, 44);
    put_be32(rsp + 44, crc);
    return OMCI_LEN;
}

int main(int argc, char **argv) {
    const char *ifname = argc > 1 ? argv[1] : "omci0";
    uint16_t data_gem = 0;
    int fd = -1, ifindex = -1;
    uint8_t buf[2048], rsp[OMCI_LEN];

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGHUP, SIG_IGN);
    openlog("zx-omcid", LOG_PID, LOG_DAEMON);
    syslog(LOG_INFO, "starting on %s", ifname);

    while (!g_stop) {
        if (fd < 0) {
            struct ifreq ifr;
            struct sockaddr_ll sll;
            fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
            if (fd < 0) { sleep(1); continue; }
            memset(&ifr, 0, sizeof(ifr));
            strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
            if (ioctl(fd, SIOCGIFINDEX, &ifr) < 0) {
                close(fd); fd = -1; sleep(1); continue;
            }
            ifindex = ifr.ifr_ifindex;
            memset(&sll, 0, sizeof(sll));
            sll.sll_family = AF_PACKET;
            sll.sll_ifindex = ifindex;
            sll.sll_protocol = htons(ETH_P_ALL);
            if (bind(fd, (struct sockaddr *)&sll, sizeof(sll)) < 0) {
                close(fd); fd = -1; sleep(1); continue;
            }
            syslog(LOG_INFO, "bound %s (ifindex=%d)", ifname, ifindex);
        }

        struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, 1000);
        if (pr < 0) {
            if (errno == EINTR) continue;
            close(fd); fd = -1; continue;
        }
        if (pr == 0) continue;

        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd); fd = -1; continue;
        }
        if (n < OMCI_LEN || buf[3] != 0x0a) continue;
        if ((buf[2] & 0x60) == 0x20) continue;

        uint32_t rx_crc = get_be32(buf + 44);
        if (rx_crc != omci_crc32(buf, 44)) {
            syslog(LOG_WARNING, "OMCI bad CRC tc=%04x", get_be16(buf));
            continue;
        }

        int dp_trigger = 0;
        int rlen = build_reply(buf, rsp, &data_gem, &dp_trigger);
        if (rlen > 0) {
            struct sockaddr_ll sll;
            memset(&sll, 0, sizeof(sll));
            sll.sll_family = AF_PACKET;
            sll.sll_ifindex = ifindex;
            sll.sll_protocol = htons(ETH_P_ALL);
            (void)sendto(fd, rsp, rlen, 0, (struct sockaddr *)&sll, sizeof(sll));
            if (dp_trigger && data_gem > 0) {
                char spec[64];
                snprintf(spec, sizeof(spec), "%u:%u:0:0:0", data_gem, data_gem);
                if (sysfs_write(DATA_PATH_SYSFS, spec) == 0 &&
                    sysfs_write(SERVICE_READY_SYSFS, "1") == 0) {
                    syslog(LOG_INFO, "OMCI provisioned data_path=%s service_ready=1", spec);
                }
            }
        }
    }

    sysfs_write(DATA_PATH_SYSFS, "clear");
    if (fd >= 0) close(fd);
    syslog(LOG_INFO, "stopped");
    closelog();
    return 0;
}
