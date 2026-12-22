# OpenWrt for ZTE ZXHN F673AV9a (ZX279128S)

Dual-slot persistent OpenWrt (`sanechips` target, Linux 6.18.55) port for the **ZTE ZXHN F673AV9a** (HW V9.0, `vid = 0x67` / `103`, China Mobile GPON ONT), leaving stock firmware untouched in Slot 1 (`kernel2`) for instant rollback and GPON fallback.

## Verified Hardware Status (Live Slot 0 Boot)
- **SoC / SMP**: Sanechips / ZTE `ZX279128S` (`cpuid=27912810`, dual Cortex-A9 @ 1 GHz, **2 CPUs online**, `2000.00 BogoMIPS`)
- **RAM**: 512 MiB DDR3 (`SK hynix H5TQ4G63EFR-RDC`, ~468 MiB usable after 38 MiB PP + 1 MiB `ramoops` reservation)
- **Flash**: 256 MiB 3.3V Micron SPI-NAND (`ID 2c-24-2c`, 128 KiB block, 2 KiB page, 128 OOB, 0 bad blocks)
- **Bootloader**: `U-Boot 2021.01 (V2.2.0P2N19)`, Non-Secure Boot, `CMCC_K419` `0x140` header + FIT (`conf@128s`) + JFFS2 marker
- **Persistent Overlay**: Writable JFFS2 `rootfs_data` (`19.1 MiB`, auto-split past `total_sz = 0xce0000` so `kernel1` CRC32 stays immutable) using on-die ECC in-data cleanmarker patches (`029`/`030`); `osgi1` (`mtd10`) is clean and read-only (duplicate label removed)
- **Soft Reboot**: Verified working autonomously via `syscon-reboot` (`crm1` offset `0x44`)
- **I2C0 & GPON BOSA DDM (Stage 3A)**:
  - `i2c-zx279128s` (`i2c@9a102000`, `100 kHz`, `irq 30`, `lsp1crpm` `i2c0_wclk`/`i2c0_pclk`)
  - `gn25l95-ddm` (`0-0050`, `hwmon0`) loads the board's own `/tagparam/bob_GN25L95_gpon.bin` read-only at boot via `/etc/init.d/gn25l95-cal` (no private blobs in repo)
  - Verified live on Slot 0: `A0` reads `ZTE_B+_G` / `GN25L95` / `1.0`, `chip_id=0xa3`, `ready=0xde`, `temp=30.140 °C`, `vcc=3.221 V`, `bias=0 µA`, `tx_pwr=0`, `status=0x40` (soft `TX_DISABLE` + `gpio3.2` `OP_TXPOWER_ON` LOW **double-locked OFF**)
- **GPON MAC/SerDes RX Monitor & DS PLOAM Sniffer (Stage 3B)**:
  - `zx279128s-gpon-rx` bound to DT node `gpon-rx@920c0000` (`GIC_SPI 34` / `GIC-0 66 Level`, with `50 ms` polling fallback if DT IRQ is absent)
  - Verified live on Slot 0 (no fiber attached): `pll_lock=1`, `rx_ready=1`, `serdes_err=0`, `rx_init=1`, `onu_state=0(O1-Initial)`, `onu_id=255`, `rx_psa_cfg=0x07d0052c`, `rx_alarm=0x30`, `irq_cnt=1 a0=1 a1=1` (zero IRQ storm)
  - **4-layer TX kill lock** kept active: `gpio3.2` `out lo`, `GN25L95 A2h[0x6e]` bit 6 (`TX_DISABLE`), `0x92040068` bit 3 (`opt_pwr_off=1`), and `0x920d8000` bit 1 (`tx_force_close=1`)
  - Exposes `summary`, `serdes`, `tx_kill`, `regs`, `stage3c_regs` (read-only ranging/EqD/T-CONT/OMCC/burst diagnostics), `ploam_fifo_raw`, `ploam_log` (64-entry ITU-T G.984.3 decoder), `serdes_err_reset`, and `clear_ploam_log` under `/sys/bus/platform/drivers/zx279128s-gpon-rx/920c0000.gpon-rx/`
  - Also registers a clean-room **`"xpon"` Generic Netlink v1** interface (`GET_LINE`, `SET_LINE`, `GET_STATUS`), **`pon0` / `omci0@pon0` skeleton netdevs** (carrier strictly OFF), and **`/sys/class/net/pon0/xpon/{data_path,service_ready,omci_msk,active_serial_number}`** matching `pbs05/openwrt-pon-userspace`, with live read-only SFF-8472 DDM telemetry fed from `gn25l95-ddm` (`error=0`, `calibration=loaded`, `tx_gate_enabled=0`, `upstream_tx_armed=0`; verified with `tools/xpon_probe.c`)
- **LuCI GPON Pages (`状态 → GPON 状态` & `网络 → GPON 配置`)**:
  - Read-only status view (`files/www/luci-static/resources/view/status/zxpon.js`) with canonical `/sys/devices/platform/soc/...` `rpcd` ACL (`13/13` sysfs reads verified `rc=0`), showing all 4 TX kill locks, `GN25L95` DDM, SerDes/MAC counters, `pon0`/`omci0` bindings, Stage 3C regs, and live DS PLOAM log (auto-refresh every 3 s)
  - UCI config form (`files/www/luci-static/resources/view/network/zxpon.js` + `files/etc/config/pon`) aligned with `pbs05/ponwrt` (`line0` / `line0_omci`: SN, Registration ID, broadband VLAN, OMCC version, Operator ID, LOID/password, Vendor/Equipment ID) without unlocking optical TX
- **Ethernet**: 4× integrated GbE PHYs (`MDIO 0x0a..0x0d`, chassis `LAN1` = `lan4` / `phy13` @ `1Gbps/Full`)
- **Wi-Fi**:
  - `radio0` (`0001:01:00.0`): MediaTek **`MT7603EN`** (`14c3:7603`, 2.4 GHz `HT20`, `kmod-mt7603`, `/wlan/caldata` 512 B)
  - `radio1` (`0000:01:00.0`): MediaTek **`MT7663EN` / `MT7613`** (`14c3:7663`, 5 GHz `VHT80`, `kmod-mt7615e` + `kmod-mt7663-firmware-ap`, `/wlan/caldata5g` 1536 B)
  - Factory MACs are read dynamically from `/tagparam/paramtag` (`TAGH0201`, `0x1a..0x6e`) at boot.
- **USB**: USB 2.0/3.0 host (`dwc3 @ 0x09100000`, `xhci-hcd`, `usb-storage`, `vfat`/`ext4`)
- **LEDs & Buttons**: 12 active-low `gpio-leds` + polled `gpio-keys-polled` (`reset`, `wlan`, `wps`)
- **Web UI & PPPoE**: Chinese LuCI (`http://192.168.100.250/`), `dropbear` SSH, `ppp`, `ppp-mod-pppoe`, `luci-proto-ppp`, `kmod-nft-offload`

## Known Limitations
- **Native GPON optical TX / OMCI dialing is NOT yet supported in OpenWrt**: Stage 3A (`i2c0` + `GN25L95` DDM) and Stage 3B (RX-only GPON MAC/SerDes + `GIC_SPI 34` IRQ + DS PLOAM sniffer) are verified live, while all 4 optical TX kill locks stay active. See [docs/gpon-ponwrt-notes.md](docs/gpon-ponwrt-notes.md) and [docs/zx279128s-gpon-architecture.md](docs/zx279128s-gpon-architecture.md). Stage 3C+ requires an isolated lab GPON OLT + `SC/UPC` 20 dB attenuator. Use Stock Slot 1 (`kernel2`) whenever live carrier GPON registration is needed.
- **Note on `i2c-tools`**: Omitted from `config/f673av9a-phase2.config` because upstream `feeds/packages` `i2c-tools` pulls in `python3` / missing `libffi` in this pinned snapshot.
- **`mt7603e` MAC**: `0001:01:00.0` currently falls back to a random MAC during probe while `mt7663` applies the patched `paramtag` MAC; Wi-Fi AP MAC can also be explicitly set in LuCI / `/etc/config/wireless`.

## UART Pinout (`X2`, 3.3V Logic, `115200 8N1`)
Counting from bottom square pad `1`:
1. `VCC` (3.3V — **DO NOT CONNECT**)
2. `TX` (connect to USB-TTL `RXD`)
3. `RX` (connect to USB-TTL `TXD`)
4. `GND` (connect to USB-TTL `GND`)

## Network Defaults & Ethernet WAN PPPoE Setup
To avoid conflicting with an upstream home router (`192.168.100.1`), OpenWrt ships with:
- All 4 ports bridged on `br-lan` at **`192.168.100.250/24`** (gateway/DNS `192.168.100.1`)
- DHCP server **disabled** (`dhcp.lan.ignore='1'`)
- Wi-Fi AP interfaces **disabled** by default (configure SSID/password in LuCI before enabling)

To turn the device into a standalone **Ethernet WAN PPPoE router** (connecting WAN to another modem/bridge):
1. Remove one port (e.g. `lan1` or `lan4` — note chassis `LAN1` is currently `lan4`) from `br-lan` in **LuCI → 网络 → 接口 → 设备**.
2. Create a new `wan` interface using **PPPoE** protocol with your broadband username/password, and assign it to the `wan` firewall zone.
3. Change `lan` IP (e.g. to `192.168.1.1`) and re-enable DHCP on `lan` once disconnected from the upstream router's LAN.

## Dual-Slot Switching & Rollback
```sh
# Check active slot, headers, and masked selector
f673-fwslot status

# Switch back to untouched Stock China Mobile V2.2.0P2N3 (Slot 1 / kernel2)
f673-fwslot switch stock
reboot

# Switch back to OpenWrt (Slot 0 / kernel1)
f673-fwslot switch openwrt
```
`f673-fwslot` preserves `USERNAME`, `USERPASSWD`, and all trailing vendor fields in `others`.

## Build & Tools
- `tools/pack_f673av9a.py`: Packs/verifies the `0x140` container header + FIT (`.itb`) + JFFS2 marker + SquashFS `rootfs` (`selftest` verified against real `mtd6`/`mtd7` dumps).
- `tools/flash_slot0.py`: Safe Slot 0 flasher with pre/post SHA256 read-back verification and strict `/proc/mtd` layout enforcement.
- `tools/ymodem_send.py` & `tools/ramboot_f673.py`: Zero-`sudo` YMODEM-1K (`460800`) RAM-boot helpers.
- `.github/workflows/build-phase2.yml`: Reproducible GitHub Actions build pinned to `Zlion-Y/openwrt-sanechips-mirror` (`db8b8d4`).

## Privacy Notice
Never commit `backup_256m/`, `*.bin`, `*.cfg`, serial numbers, MAC addresses, or `others` `USERPASSWD` values.

## Credits
- `Zlion-Y/openwrt-sanechips-mirror` (`pr-zte-zxhn-h3600`, OpenWrt PR #25469 by Navid Ghahremani)
- `Zlion-Y/zte-e2631-openwrt` (patches `029`/`030`/`031`)
- `JingAr87/fantastic-goggles` (F6600P `crm1` PCIe PHY & `base-files` reference)
- `pbs05/ponwrt` (Stage-3 PonWrt/OMCI architecture reference)
