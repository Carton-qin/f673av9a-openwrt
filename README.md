# 中兴 ZXHN F673AV9a (ZX279128S) OpenWrt 适配

面向中国移动 **ZTE ZXHN F673AV9a**（硬件 `V9.0`，GPON 光猫）的双槽位持久化 OpenWrt（`sanechips` 目标，Linux `6.18.55`）适配仓库。原厂固件完整保留在 **Slot 1（`kernel2`）** 中且设为只读，随时可一键切回原厂作为现网 GPON 兜底。

---

## 最新 Release

- **版本**：[`v2027.01.03-stage3e-ubi`](https://github.com/Carton-qin/f673av9a-openwrt/releases/tag/v2027.01.03-stage3e-ubi)
- **文件**：`f673av9a-openwrt-stage3e-ubi-factory.bin`
- **大小**：`25,165,824 B`（`0x1800000` / `24.00 MiB`）
- **SHA-256**：`76021da268ce6b9529500d1daad0b94e57aa4d60c63ebf23c34c4b8500cb78c2`
- **包含特性与修复**：
  - 默认主题 **`luci-theme-design` v7.2**（Apache-2.0，来自 `fxfall/ZWRT`，保留 `bootstrap` 作备选），支持跟随系统 / 强制亮色 / 强制暗色切换及移动端底部导航栏；
  - 统一 **`网络 → PON 光口接入`** 界面（对齐 ZWRT 三标签页布局：`链路与光功率` / `自定义参数` / `诊断与备份`）；
  - 默认路由器模式：外壳 **`LAN1`** 为 **WAN**（DHCP + `wan6`），**`LAN2`–`LAN4`** 为 **LAN**（`192.168.101.1/24`，开启 DHCPv4 与 IPv6 hybrid）；
  - **`mt76` L2C-310 互连死锁修复**（[`003-wifi-mt76-serialize-mmio-reads-with-l2c-io-lock.patch`](patches/mt76/003-wifi-mt76-serialize-mmio-reads-with-l2c-io-lock.patch)）：解决 5G 高负载下整机卡死 / 看门狗复位重启问题；
  - **`mt7603e` 512 B 校准修复**（[`002-wifi-mt76-eeprom-firmware-fallback.patch`](patches/mt76/002-wifi-mt76-eeprom-firmware-fallback.patch)）、网口与外壳丝印 1:1 对齐、独立固定 MAC 与 `paramtag` MAC 合法性校验（过滤 `vid=53` 等批次的 ASCII 误读）；
  - 内置 `PassWall` v2 及精简版 `xray-core`（打包于 SquashFS 中，避免撑爆 `/overlay`）。

> **提示**：近期提交带 `[skip ci]`，**GitHub Actions 中旧的预编译产物不包含上述修复与新界面**，请直接下载最新 Release 或拉取 `main` 分支自行编译。

---

## 兼容性说明（是否需要拆机？）

**不支持在原厂网页后台直接上传刷机。** 请按设备现状判断：

| 设备现状 | 是否可刷 | 是否需拆机 | 说明 |
| :--- | :---: | :---: | :--- |
| 已运行本项目 OpenWrt（升级新版） | ✅ | 否 | 备份 `/etc/config/*` 后执行 `sysupgrade -F -n` |
| 原厂 `F673AV9a`（`U-Boot 2021.01`，未开 Telnet） | ✅ | **是** | 需接 `X2` TTL 串口进 U-Boot 通过 TFTP 或 `ramboot` 刷入 |
| 原厂 `F673AV9a`（已拿到 root Telnet / SSH） | ⚠️ | 理论上可免拆 | 仍建议接 TTL 兜底，务必先备份原机分区再写 `kernel1` |
| 旧版 `U-Boot 2013.04`（如 Issue #2） | ❌（暂不可直刷） | **是** | 需先升级为兼容的 `U-Boot 2021.01`，否则不认 `CMCC_K419` FIT 镜像 |
| 不同硬件批次（如 `vid=53` vs `vid=103`） | ⚠️ | **是** | `paramtag`/`wlan` 偏移可能不同，切勿刷入他人备份分区 |
| 其他型号光猫（如 `G7615V2` 等） | ❌ | — | SoC / DTS / 闪存布局完全不同，刷入必变砖 |

> **安全底线**：首次刷机前**务必备份本机** `u-boot`、`others`、`tagparam`、`wlan`、`usercfg`、`kernel2`；**严禁写入** `u-boot`、`tagparam`、`wlan`、`usercfg`、`middleware`、`kernel2`、`osgi1`、`osgi2`、`plugin_data`、`reserved`。

---

## 默认网络与访问方式

刷入 `v3-design` 并首次启动后（未做自定义修改时）：

- **WAN 口**：外壳 `LAN1`（系统 `lan1`），默认 `DHCP` 客户端（`hostname=F673AV9a`），启用 `wan6`（`DHCPv6` + `odhcpd` relay-hybrid）；
- **LAN 口**：外壳 `LAN2`–`LAN4`（系统 `lan2`–`lan4`）桥接在 `br-lan`，静态 IP **`192.168.101.1/24`**，开启 DHCPv4（`100`–`249`）与 IPv6 hybrid；
- **管理地址**：请将电脑接在 **`LAN2`–`LAN4`** 访问 **`http://192.168.101.1/`** 或 `ssh root@192.168.101.1`（首次启动默认无密码，请第一时间设置密码）；
- **Wi-Fi**：默认关闭（在 LuCI 配好 SSID 与密码后再启用）；
- **独立固定 MAC**：从 `/tagparam/paramtag` 动态派生并校验合法性，`br-lan` 用 `base`，`base+1`/`base+2` 预留给 2.4G/5G 无线，`lan1`–`lan4` 分别为 `base+3`～`base+6`；
- **切换拨号模式**：在 **LuCI → 网络 → 接口** 中编辑 `wan` 改为 `PPPoE`（或任意调整 `br-lan` 端口成员）即可。

---

## 刷机与升级步骤

### 1. UART 串口定义（`X2`，3.3V，`115200 8N1`）

从底部方孔 `1` 开始数：
1. `VCC`（3.3V，**切勿连接**）
2. `TX`（接 USB-TTL 的 `RXD`）
3. `RX`（接 USB-TTL 的 `TXD`）
4. `GND`（接 USB-TTL 的 `GND`）

### 2. 从已有 OpenWrt 升级（免拆机）

因 `platform.sh` 暂未实现配置自动保留（`platform_copy_config`），升级统一使用 `sysupgrade -F -n`：

```sh
# 1) 在电脑上先备份配置
ssh root@192.168.101.1 'tar czf - -C /etc config dropbear' > uci-backup.tar.gz

# 2) 上传新镜像并核对 SHA-256
scp -O f673av9a-openwrt-passwall-v3-design-factory.bin root@192.168.101.1:/tmp/factory.bin
ssh root@192.168.101.1 'sha256sum /tmp/factory.bin'

# 3) 执行升级（保留 Slot 1 / kernel2 原厂系统不动）
ssh root@192.168.101.1 'sysupgrade -F -n /tmp/factory.bin'
```

### 3. 首次从 U-Boot 刷入（TFTP）

> **关键提醒**：必须按**镜像实际字节长度**写入 `kernel1`（`v3-design` 为 **`0x1700000`**）！先擦除整个 `0x2000000` 区域，再写入 `0x1700000`；**切勿写成 `0x2000000`**，否则尾部垃圾数据会进入 `rootfs_data` 导致大量 JFFS2 CRC 报错。

在 `U-Boot 2021.01` 命令行下（按你的电脑 TFTP 地址调整 `serverip`/`ipaddr`）：

```text
setenv ipaddr 192.168.1.10
setenv serverip 192.168.1.100
tftpboot 0x44000000 f673av9a-openwrt-passwall-v3-design-factory.bin
nand erase 0x1a00000 0x2000000
nand write 0x44000000 0x1a00000 0x1700000
```

确认启动槽位为 `Slot 0`（`BootImageNum=0x00000000`）后 `reset` 重启即可。也可用仓库自带的 `tools/ymodem_send.py` / `tools/ramboot_f673.py` 进内存后通过 `tools/flash_slot0.py` 安全刷写（含刷前后 SHA-256 读回校验）。

### 4. 双槽位切换与回退原厂

```sh
# 查看当前启动槽位、镜像头信息与选择标志
f673-fwslot status

# 切回原厂中国移动固件 V2.2.0P2N3（Slot 1 / kernel2）
f673-fwslot switch stock
reboot

# 切回 OpenWrt（Slot 0 / kernel1）
f673-fwslot switch openwrt
reboot
```

`f673-fwslot` 会完整保留 `others` 分区里的 `USERNAME`、`USERPASSWD` 等原厂字段。

---

## 硬件与功能状态（Slot 0 实机验证）

- **SoC / 内存**：中兴微电子 `ZX279128S`（双核 Cortex-A9 @ 1 GHz，`2000.00 BogoMIPS`），512 MiB DDR3（预留 PP 与 `ramoops` 后可用约 468 MiB）
- **闪存 / Overlay（UBI）**：256 MiB 3.3V Micron SPI-NAND（`MT29F2G01ABAGDWB`，128 KiB 块）。Slot 0 已拆分为 `kernel`（`5 MiB` @ `0x01a00000`，`0x140` 头 CRC 仅覆盖此不可变区域）+ **`ubi`**（`27 MiB` @ `0x01f00000`，内含只读 SquashFS `rootfs` 卷与自动扩容的 UBIFS `rootfs_data` 卷，`ubi.mtd=ubi,0,5` 优化坏块预留至 `10` PEB），`osgi1` 保持只读
- **引导 / 软重启**：`U-Boot 2021.01`（非安全启动，`CMCC_K419` `0x140` 头 + FIT `conf@128s`），`syscon-reboot`（`crm1` 偏移 `0x44`）正常
- **以太网**：4× 内置千兆 PHY（`MDIO 0x0a..0x0d`），外壳 `LAN1`–`LAN4` 与系统 `lan1`–`lan4` 及 LED 1:1 对齐
- **无线 Wi-Fi**：
  - `radio0`（2.4 GHz `HT20`）：MediaTek **`MT7603EN`**（`14c3:7603`，`/wlan/caldata` `512 B`）
  - `radio1`（5 GHz `VHT80`）：MediaTek **`MT7663EN` / `MT7613`**（`14c3:7663`，`/wlan/caldata5g` `1536 B`）
- **I2C0 与光模块监控（Stage 3A）**：`i2c-zx279128s`（`i2c@9a102000`）+ 只读 `gn25l95-ddm`（`0-0050`，`hwmon0`），开机通过 `/etc/init.d/gn25l95-cal` 只读加载本机 `/tagparam/bob_GN25L95_gpon.bin`（仓库不含任何私有校准文件）
- **原生 GPON 收发、OMCI 与数据面（Stage 3B–3E，已在实验 mini-OLT `G7615V2` 实机跑通）**：
  - `zx279128s-gpon-rx`（`GIC_SPI 34` / 50 ms 轮询回退）+ `zx279128s-main.c` 补丁 [`002-zx279128s-eth-npp-ram-init.patch`](patches/sanechips-files/002-zx279128s-eth-npp-ram-init.patch)（触发 NPP RAM init 脉冲 `0x1c0008`/`0x1c000c`，打通 `UOPC` 上行出队）；
  - 实现受控的 `O2 → O3 → O4 → O5` PLOAM 状态机、BWmap/T-CONT、`omci_gem=0`（`omcc_valid`）及下行数据 GEM Port-ID 过滤，`pon0` / `omci0@pon0` 已可双向收发；
  - 新增轻量化常驻守护进程 [`tools/zx-omcid/zx-omcid.c`](tools/zx-omcid/zx-omcid.c)（支持 G.988 基础 OMCI、`ANI-G` ME `0x0107` 实时上报 GN25L95 RX/TX 光功率）与自启脚本 [`files/etc/init.d/zx-gpon`](files/etc/init.d/zx-gpon)（开机从只读 `mtd2` `paramtag` 读取本机 SN，不打印、不落盘）；
  - 已对接 `ZTE ZXHN G7615V2`（ZWRT）达到 `OMCI_SYNCED`、双向 `ping` 0% 丢包（约 `0.9 ms`），并可将 `pon0` 作为 `WAN` 通过 DHCP 上网；
  - 驱动默认仍保留四重光发射安全锁（`gpio3.2` `out lo`、`TX_DISABLE=1`、`opt_pwr_off=1`、`tx_force_close=1`、`allow_lab_tx=0`），仅在检测到光信号且无 LOS/LOF 时由 `zx-gpon` 按突发模式解锁。
- **LuCI 界面**：
  - 默认主题 `luci-theme-design` v7.2（亮/暗色 + 移动端底栏 + `系统 → Design 主题设置`）；
  - **`网络 → PON 光口接入`**：三标签页整合——**`链路与光功率`**（Hero 状态头、四重锁、SFF-8472 DDM、SerDes/协议计数与 `pon0`/`omci0` 接口表）、**`自定义参数`**（`链路与硬件` / `OLT 认证` / `ONU 标识` / `安全与通道`，保存不会解锁激光发射）与 **`诊断与备份`**（下行 PLOAM 环形缓冲筛选、Stage 3C 寄存器与原始 `regs` 快照）。
- **USB / LED / 按键**：USB 2.0/3.0 主机（`dwc3 @ 0x09100000`，支持 U 盘存储），12 颗低有效 `gpio-leds` 与轮询按键（`reset`、`wlan`、`wps`）。

---

## 已知限制与常见问题

- **GPON 现网兼容与直连安全提示**：OpenWrt 原生 GPON 已在带 **`20 dB` `SC/UPC` 固定衰减器** 的实验 mini-OLT（`G7615V2`）上完整跑通 `O5`、`OMCI_SYNCED`、实时 DDM 上报与 `pon0` 上网；**尚未在运营商现网 OLT（如 LOID/VLAN/PPPoE/多业务模板）上验证**，若需复杂现网认证或兜底，请切回 **Slot 1（`kernel2`）**。直连实验 OLT 时务必始终保留 `20 dB` 衰减器，切勿摘除直连。
- **`zx-omcid` 为精简实现**：当前已覆盖 `G7615V2` 所需的 G.988 基础 OMCI 流程与 `ANI-G`（`0x0107`）光功率上报，暂不包含完整的 `VLAN`/多播/VEIP/TR-069/LOID MIB 模板。
- **启动时报大量 `jffs2` CRC 错误**：常见于 U-Boot 刷写长度填成 `0x2000000`（超出镜像实际大小），请擦除 `0x1a00000` 长度 `0x2000000` 后重新按 **`0x1700000`** 写入。
- **U-Boot 报 `not cmcc_k419!` 或 `FDT and ATAGS support not compiled in`**：常见于旧版 `U-Boot 2013.04` 或直接用 Legacy `uImage` 引导；请先确认 `U-Boot 2021.01` 并刷入 Release 中的 `*-factory.bin`。
- **`vid=53` 等其他批次网口 MAC 异常（如 `"V2.2.0"`）**：新版 `02_network` 与 `11-mt76-caldata` 已增加 `f673_is_valid_factory_mac()` 自动跳过非法 ASCII 串。
- **`i2c-tools`**：当前快照下上游 `feeds/packages` 的 `i2c-tools` 会拉入 `python3` / 缺失 `libffi`，暂未加入默认配置。

---

## 仓库目录与构建

```text
dts/                # ZX279128S F673AV9a 设备树
drivers/            # 原生驱动（i2c-zx279128s / gn25l95-ddm / zx279128s-gpon-rx）
patches/            # kernel-6.18、sanechips 时钟与 mt76 补丁（含 002/003）
packages/           # 随仓库内置的 luci-theme-design v7.2（Apache-2.0）
base-files/         # 01_leds / 02_network / 11-mt76-caldata / f673-fwslot / platform.sh
files/              # 首次启动默认配置、gn25l95-cal 服务、统一 zxpon LuCI 页面
config/             # initramfs / phase2 构建配置
tools/              # pack_f673av9a.py / flash_slot0.py / ramboot_f673.py / ymodem_send.py
.github/workflows/  # build-phase2.yml 可复现构建工作流
```

- **打包校验**：`python3 tools/pack_f673av9a.py pack/info`
- **安全刷写**（内存版环境下）：`python3 tools/flash_slot0.py --host <IP> --image <factory.bin>`

---

## 隐私说明

请勿向公开仓库提交 `backup_256m/`、`*.bin`、`*.cfg`、原厂闭源 `.ko`、序列号（SN）、LOID、MAC 地址、Wi-Fi 密码、`USERPASSWD`、`/tagparam/bob_GN25L95_gpon.bin` 或代理节点配置。

## 致谢

- `Zlion-Y/openwrt-sanechips-mirror`（`pr-zte-zxhn-h3600`，OpenWrt PR #25469 by Navid Ghahremani）
- `Zlion-Y/zte-e2631-openwrt`（补丁 `029`/`030`/`031`）
- `JingAr87/fantastic-goggles`（F6600P `crm1` PCIe PHY 与 `base-files` 参考）
- `pbs05/ponwrt`（Stage 3 PonWrt / OMCI 架构参考）
- `fxfall/ZWRT`（`luci-theme-design` v7.2 主题与 `PON 光口接入` 界面布局参考）
