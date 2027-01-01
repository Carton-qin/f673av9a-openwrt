# 中兴 ZXHN F673AV9a (ZX279128S) OpenWrt 适配

面向中国移动 **ZTE ZXHN F673AV9a**（硬件 `V9.0`，`vid = 0x67` / `103`，GPON 光猫）的双槽位持久化 OpenWrt（`sanechips` 目标，Linux `6.18.55`）适配仓库。原厂固件完整保留在 **Slot 1（`kernel2`）** 中且设为只读，随时可一键切回或作为 GPON 兜底。

> **重要提示（卡死 / 自动复位重启修复）**
> - 提交 **`68a8be4`**（[003-wifi-mt76-serialize-mmio-reads-with-l2c-io-lock.patch](patches/mt76/003-wifi-mt76-serialize-mmio-reads-with-l2c-io-lock.patch)）已修复 `ZX279128S` 上 `mt76` 并发读写 PCIe 与 L2C-310 缓存维护冲突导致**整机卡死（开看门狗则表现为定时复位重启）**的问题。
> - 提交 **`e033495`** 已将 `lan1`–`lan4` 与外壳丝印 **1:1 对齐**、分配独立固定 MAC，并修复 `mt7603e`（2.4G）`512 B` 校准文件未加载导致的随机 MAC 问题。
> - 提交 **`491a33b`** 已集成 **`luci-theme-design` v7.2** 默认主题（保留 `bootstrap` 作备选，支持亮/暗色切换），将 GPON 状态与配置合并为 **`网络 → PON 光口接入`**（对齐 ZWRT 三标签页布局），并新增 `paramtag` MAC 合法性校验（过滤 `vid=53` 等批次的 ASCII 误读）。
> - 近期提交带 `[skip ci]`，**GitHub Actions 中旧的预编译产物不包含以上修复**，请拉取最新 `main` 分支自行编译或下载最新 Release。

## 已在实机验证的硬件状态（Slot 0 启动）
- **SoC / 多核**：中兴微电子 `ZX279128S`（`cpuid=27912810`，双核 Cortex-A9 @ 1 GHz，**双核在线**，`2000.00 BogoMIPS`）
- **内存**：512 MiB DDR3（预留 38 MiB PP + 1 MiB `ramoops` 后可用约 468 MiB）
- **闪存**：256 MiB 3.3V Micron SPI-NAND（`ID 2c-24-2c`，128 KiB 块，2 KiB 页，128 OOB）
- **引导**：`U-Boot 2021.01 (V2.2.0P2N19)`，非安全启动，`CMCC_K419` `0x140` 头 + FIT（`conf@128s`）+ JFFS2 标记块
- **持久化 Overlay**：可写 JFFS2 `rootfs_data`（使用 `029`/`030` 补丁支持片上 ECC 数据内 cleanmarker）；`osgi1`（`mtd10`）保持只读
- **软重启**：已通过 `syscon-reboot`（`crm1` 偏移 `0x44`）验证正常
- **I2C0 与 GPON BOSA 光模块监控（Stage 3A）**：
  - `i2c-zx279128s`（`i2c@9a102000`，`100 kHz`，`lsp1crpm` 时钟）
  - `gn25l95-ddm`（`0-0050`，`hwmon0`）开机通过 `/etc/init.d/gn25l95-cal` 只读加载本机 `/tagparam/bob_GN25L95_gpon.bin`（仓库不含任何私有校准文件）
  - 实机验证：`A0` 识别为 `ZTE_B+_G` / `GN25L95` / `1.0`，`chip_id=0xa3`，`ready=0xde`，温度/电压读数正常，`bias=0 µA`，`tx_pwr=0`，`status=0x40`（`TX_DISABLE` + `gpio3.2` 双重锁死关闭）
- **GPON MAC/SerDes 只收监控与下行 PLOAM 抓包（Stage 3B / 3C 骨架）**：
  - `zx279128s-gpon-rx` 绑定 `gpon-rx@920c0000`（`GIC_SPI 34` / `GIC-0 66 Level`，支持 `50 ms` 轮询回退）
  - **四重光发射安全锁强制开启**：`gpio3.2` `out lo`、`GN25L95 A2h[0x6e]` bit 6（`TX_DISABLE`）、`0x92040068` bit 3（`opt_pwr_off=1`）、`0x920d8000` bit 1（`tx_force_close=1`），`allow_lab_tx=0`
  - 已暴露只读 sysfs（`summary`、`serdes`、`tx_kill`、`regs`、`stage3c_regs`、`ploam_fifo_raw`、`ploam_log`）
  - 已注册干净重写的 **`"xpon"` Generic Netlink v1** 接口（`GET_LINE`、`SET_LINE`、`GET_STATUS`）、**`pon0` / `omci0@pon0` 骨架网口**（carrier 强制关闭）与 `/sys/class/net/pon0/xpon/*`（对齐 `pbs05/openwrt-pon-userspace`），并接入 `gn25l95-ddm` 的 SFF-8472 DDM 遥测
- **LuCI 主题与统一 GPON 页面**：
  - 默认主题为 **`luci-theme-design` v7.2**（来自 `fxfall/ZWRT`，Apache-2.0，保留 `bootstrap` 作备选），支持跟随系统 / 强制亮色 / 强制暗色切换及移动端底部导航栏；
  - 原 `状态 → GPON 状态` 与 `网络 → GPON 配置` 已合并为 **`网络 → PON 光口接入`**，包含三个标签页：**「链路与光功率」**（Hero 状态头、4 格磁贴、四重发射锁、SFF-8472 DDM、协议计数与 `pon0`/`omci0` 接口表）、**「自定义参数」**（`链路与硬件` / `OLT 认证` / `ONU 标识` / `安全与通道` 四子标签页，保存不会解锁激光发射）与 **「诊断与备份」**（下行 PLOAM 环形缓冲筛选与深色终端、Stage 3C 寄存器与原始 `regs` 快照）
- **以太网（已与外壳 1:1 对齐）**：
  - 4× 内置千兆 PHY（`MDIO 0x0a..0x0d`），DTS 与 `01_leds` 已按硬件实测反转映射：**外壳 `LAN1`–`LAN4` = 系统 `lan1`–`lan4`**（`lan1` 对应 `phy13`，`lan4` 对应 `phy10`）
  - `02_network` 启动时从 `/tagparam/paramtag` 动态派生固定 MAC 并校验合法性（过滤 `"V2.2.0"` 等 ASCII 误读），`99-f673av9a-defaults` 在 `config_generate` 之后为 `br-lan` 保留 `base`、为 `lan1`–`lan4` 恢复独立 MAC `base+3`～`base+6`（`base+1`/`base+2` 预留给 2.4G/5G 无线），互不冲突
- **Wi-Fi（已修复 L2C 死锁与 2.4G 随机 MAC）**：
  - `radio0`（`0001:01:00.0`）：MediaTek **`MT7603EN`**（`14c3:7603`，2.4 GHz `HT20`，`/wlan/caldata` `512 B`）
  - `radio1`（`0000:01:00.0`）：MediaTek **`MT7663EN` / `MT7613`**（`14c3:7663`，5 GHz `VHT80`，`/wlan/caldata5g` `1536 B`）
  - 已通过 `003` 补丁修复开热点跑流量时 L2C-310 + PCIe MMIO 并发读死锁（实测 5G `VHT80` 大流量连续稳定运行，零卡死）；已通过 `002` 补丁修复 `mt7603e_eeprom.bin`（`512 B`）跳过加载问题，固定使用原厂 2.4G/5G MAC
- **USB**：USB 2.0/3.0 主机（`dwc3 @ 0x09100000`，`xhci-hcd`，支持 U 盘存储）
- **LED 与按键**：12 颗低有效 `gpio-leds` + 轮询模式 `gpio-keys-polled`（`reset`、`wlan`、`wps`）
- **管理界面与拨号**：中文 LuCI（默认 `http://192.168.100.250/`）、`dropbear` SSH、`ppp` / `ppp-mod-pppoe`、`kmod-nft-offload`

## 已知限制
- **OpenWrt 下暂不支持原生 GPON 激光发射与 OMCI 上线拨号**：Stage 3A/3B（只收监控 + 协议栈骨架 + LuCI 页面）已实机验证，四重光发射安全锁默认强制关闭。架构与进展见 [docs/gpon-ponwrt-notes.md](docs/gpon-ponwrt-notes.md) 和 [docs/zx279128s-gpon-architecture.md](docs/zx279128s-gpon-architecture.md)。后续 Stage 3C+ 需要隔离的实验用 GPON OLT + `SC/UPC` `20 dB` 衰减器；如需连接运营商现网光纤，请切回原厂 **Slot 1（`kernel2`）**。
- **`i2c-tools`**：因该快照下上游 `feeds/packages` 的 `i2c-tools` 会拉入 `python3` / 缺失 `libffi`，暂未加入 `config/f673av9a-phase2.config`。

## UART 串口定义（`X2`，3.3V 电平，`115200 8N1`）
从底部方孔 `1` 开始数：
1. `VCC`（3.3V，**切勿连接**）
2. `TX`（接 USB-TTL 的 `RXD`）
3. `RX`（接 USB-TTL 的 `TXD`）
4. `GND`（接 USB-TTL 的 `GND`）

## 默认网络与自定义 WAN / LAN 设置
为避免直连上级路由（`192.168.100.1`）时产生 IP / DHCP 冲突，固件首次启动默认：
- 4 个网口全部桥接在 `br-lan`，静态 IP **`192.168.100.250/24`**（网关/DNS `192.168.100.1`）
- **关闭** LAN DHCP 服务（`dhcp.lan.ignore='1'`）
- Wi-Fi 默认**关闭**（在 LuCI 配好 SSID 和密码后再开启）

改为普通 **Ethernet WAN 路由器**（任意网口都可自定义）：
1. 在 **LuCI → 网络 → 接口 → 设备** 中编辑 `br-lan`，取消勾选要设为 WAN 的网口（如外壳 `LAN1` 对应的 `lan1`）。
2. 切回 **接口** 标签页，编辑/新建 `wan`（可选 `DHCP` 或 `PPPoE` 拨号），绑定刚移出的网口并归入 `wan` 防火墙区域；如上级支持 IPv6，可新建 `wan6`（设备选 `@wan`，协议 `DHCPv6`）。
3. 脱离原上级网段后，可将 `lan` 改为独立网段（如 `192.168.101.1`）并重新开启 LAN DHCP。

## 双槽位切换与回退原厂
```sh
# 查看当前启动槽位、头信息与选择标志
f673-fwslot status

# 切回原厂中国移动固件 V2.2.0P2N3（Slot 1 / kernel2）
f673-fwslot switch stock
reboot

# 切回 OpenWrt（Slot 0 / kernel1）
f673-fwslot switch openwrt
```
`f673-fwslot` 会完整保留 `others` 分区里的 `USERNAME`、`USERPASSWD` 等原厂字段。

## 构建与工具
- `tools/pack_f673av9a.py`：打包/校验 `0x140` 容器头 + FIT（`.itb`）+ JFFS2 标记块 + SquashFS `rootfs`。
- `tools/flash_slot0.py`：安全的 Slot 0 刷写脚本，含刷前后 SHA256 读回校验与 `/proc/mtd` 布局校验。
- `tools/ymodem_send.py` 与 `tools/ramboot_f673.py`：免 `sudo` 的 YMODEM-1K（`460800`）内存启动脚本。
- `.github/workflows/build-phase2.yml`：基于 `Zlion-Y/openwrt-sanechips-mirror`（`db8b8d4`）的 GitHub Actions 可复现构建工作流（自动应用 `patches/mt76/*.patch`）。

## 隐私说明
请勿提交 `backup_256m/`、`*.bin`、`*.cfg`、原厂闭源 `.ko`、序列号（SN）、LOID、MAC 地址或 `others` 分区中的 `USERPASSWD`。

## 致谢
- `Zlion-Y/openwrt-sanechips-mirror`（`pr-zte-zxhn-h3600`，OpenWrt PR #25469 by Navid Ghahremani）
- `Zlion-Y/zte-e2631-openwrt`（补丁 `029`/`030`/`031`）
- `JingAr87/fantastic-goggles`（F6600P `crm1` PCIe PHY 与 `base-files` 参考）
- `pbs05/ponwrt`（Stage 3 PonWrt / OMCI 架构参考）
