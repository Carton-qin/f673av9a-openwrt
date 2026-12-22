# ZX279128S Native GPON & PonWrt Clean-Room Architecture Spec

This document consolidates offline static analysis of the stock Linux 4.19 kernel modules and userspace assets from our backed-up **ZTE ZXHN F673AV9a** (`ZX279128S`, HW V9.0, `vid = 0x67` / `103`, SW `V2.2.0P2N3`). All extracted vendor binaries remain strictly local/untracked; only clean-room hardware facts and open-source design plans belong in this repository.

> [!CAUTION]
> **Optical Safety Gate**: Do **not** assert `OP_TXPOWER_ON` (`<&gpio3 2>`) on a live carrier PON splitter until burst-mode TX timing, laser shutdown, and rogue-ONU kill logic are validated on an **isolated lab OLT** with an optical attenuator. Stage 3A is strictly **read-only / RX-only**.

---

## 1. Stock Module Inventory (All Unstripped ARMv7 ELF, Linux 4.19.136)

| Module / Binary | Size | License Tag | Role |
| --- | --- | --- | --- |
| `GN25L95.ko` | 31 KiB | Dual BSD/GPL | Semtech `GN25L95` BOSA driver (`/dev/bob_dev`, SFF-8472 `A0h`/`A2h`, profile CRC32) |
| `optical.ko` | 42 KiB | — | Optical telemetry wrapper over `bob_i2c_*` / `i2c_*` |
| `bspdriver.ko` | — | — | `bob_i2c_readb`/`writeb`, `bsp_bob_i2c_probe`, `hw_power_optx_set`, `hw_led_los_ioctl` |
| `zx_ponreg.ko` | 5.1 KiB | GPL | Raw word-indexed MMIO accessor (`fpga_read_reg(idx)` / `fpga_write_reg(idx, val)`) |
| `zte_gpon_12x_12xs.ko` | 294 KiB | — | Complete GPON MAC/PLOAM/O1–O5 SM, AllocID/T-CONT, GEM, AES, FEC, BER, OMCC, DG (771 `T` syms) |
| `gpondrv.ko` | 67 KiB | — | `/dev/gpondrv_dev` ioctl dispatcher & `/proc` (`poninfo`, `flowrate`) |
| `plat_128s.ko` | 212 KiB | — | `zte,zx27912x-pon` probe, `serdes` init (`serdes@9FE00000`), `pon_npp`, `pon_pp`, `pon_tm` BMU/DMA |
| `tm_128s.ko` / `switch.ko` / `idmfdb.ko` | 1.4M / 193K / 48K | — | Traffic manager queues, switch, FDB/IDM offload glue |
| `/bin/gpon_omci` | 1.1 MiB | — | Userspace OMCI daemon |
| `/bin/bobtest`, `opticaltst`, `gpontest` | 14–25 KiB | — | Factory/diagnostic CLI tools |

---

## 2. Verified Hardware Facts

### 2.1 I²C Bus & BOSA (`GN25L95`)
- **I²C controller** (`f673av9a_vendor.dts`):
  - Node: `i2c@9a102000` (`compatible = "zte,zx-i2c"`, `reg = <0x9a102000 0x40>`)
  - IRQ: `GIC_SPI 22` (`0x16`, level high)
  - Bus clock: `100 kHz` (`clock-frequency = <100000>`)
  - Pinmux: `i2c0_pins` (`p0-13`, `p0-14`)
  - Reset/Clock: `i2c0_clk` under `lsp1crpm`
  - TX power-down GPIO: `tx-pwrdown-gpio = <&gpio3 2 0>` (`OP_TXPOWER_ON`, flat GPIO `50`)
  - Linux driver status: `zx_i2c_probe` exists in stock 4.19 `vmlinux`; mainline 6.18 does **not** ship a `zte,zx-i2c` driver, so Stage 3A needs a small `i2c-zx279128s.c` bus driver (or `i2c-gpio` fallback if muxed to GPIO).
- **7-bit I²C slave addresses**:
  - `0x50` (`A0h`): SFF-8472 static ID / vendor page (`256` B)
  - `0x51` (`A2h`): SFF-8472 diagnostics & extended register pages (`256` B lower + paged upper tables selected via `A2h:0x7F`)
- **Verified `GN25L95` probe sequence** (`GN25L95.ko` `bob_init`):
  1. Probe `0x50` (`bsp_bob_i2c_probe(0x50, 0, 0)`).
  2. Write 4-byte access password to `0x51` (`0xA2`) register `0x7B` (needed for table writes / protected pages; exact value to be confirmed from the const-pool literal referenced in `bob_init+0x2e4c` before implementing writes).
  3. Select Table 2: write `0x02` to `0x51` reg `0x7F`, wait ~5 ms.
  4. Read Chip ID from `0x51` reg `0xD1` (expect `> 0xA2` for `GN25L95`).
  5. Read status/ready flag from `0x51` reg `0xC0` bit 0.
- **Calibration file layout**:
  - Factory profiles in stock `/etc/BOB_GN25L95_GPON_ZX279128S_103.bin` (`103` = `0x67` = F673AV9a): **`1024` B** = `A0h` (`0x000..0x0ff`), `A2h` lower (`0x100..0x1ff`, standard SFF-8472 temp/voltage alarm thresholds verified), `A2h` Table 0 (`0x200..0x2ff`), `A2h` Table 2 (`0x300..0x3ff`, LUT).
  - Per-unit `/tagparam/bob_GN25L95_gpon.bin`: **`1028` B** = `1024` B tables + `4` B CRC32 (matches `Crc32_table` in `GN25L95.ko`).
- **Standard SFF-8472 read-only DDM offsets (`A2h` lower, `0x51`)**:
  - `0x60..0x61`: Temperature (signed 16-bit BE, `1/256 °C`)
  - `0x62..0x63`: Vcc (unsigned 16-bit BE, `0.1 mV`)
  - `0x64..0x65`: TX Bias Current (unsigned 16-bit BE, `2 µA`)
  - `0x66..0x67`: TX Power (unsigned 16-bit BE, `0.1 µW`)
  - `0x68..0x69`: RX Power (unsigned 16-bit BE, `0.1 µW`)

### 2.2 PON MAC / SerDes / Data Path
- **`zx_ponreg.ko`** maps the PON register window (`pon@92000000` in vendor DTS; stock static VA `0xf4000000`) with **32-bit word indexing**: `addr = base + (reg_idx << 2)`.
- **`zte_gpon_12x_12xs.ko`** cleanly routes hardware access through an indirect register callback table (`zteGponAsicOnuGlbRegRead` / `zteGponAsicOnuGlbRegWrite`) plus `fpga_read_reg` / `fpga_write_reg`:
  - Observed register clusters via direct `fpga_*_reg` calls relative to `0x92000000`: `0x00000..0x03fff`, `0x04000..0x0bfff`, `0x10000..0x23fff`, `0x2c000..0x33fff`, `0x40000..0x43fff`, `0xc4000..0xc7fff` (62 distinct literal call sites; additional indirect sites live inside the `OnuGlbReg` callback table).
  - Key safety registers discovered in `zteGponOnuMac*`:
    - `OnuGlbReg 0x18f`: Optical power config (`zteGponOnuMacOptPowerConfigSet`, `1` = off / `0` = on)
    - `OnuGlbReg 0x0c2`: Force laser TX close (`zteGponOnuMacOnuLaserTxForceCloseSet`, **hardware kill switch**)
    - `OnuGlbReg 0x046`, `0x00c..0x00e`: RX FEC config (`zteGponOnuMacRxFecConfigSet`)
- **External kernel dependencies of `zte_gpon_12x_12xs.ko`** are surprisingly small:
  - `fpga_read_reg` / `fpga_write_reg` (MMIO)
  - `register_gmac_int` / `register_dg_int` (PON & Dying Gasp IRQs)
  - `hw_power_optx_set` (TX laser GPIO `gpio3 2`)
  - 4 `tm_*` queue/rate-limit calls (`tm_sch_secsch_sp_dwrr_cfg_set`, `tm_set_cpu_rate_limit`, `tm_tcont_que_sch_sp_dwwr_mod_set`, `tm_tcont_que_sch_weight_set`)
- **Remaining unknowns (Stage 3C+)**:
  - `serdes_mode_set(1)` vs U-Boot's live `r24` value (verify once a real GPON optical downlink is connected).
  - Exact `oam_omci_flag` / OMCC TX queue ID & `desc[0]`/`desc[1]` encoding for upstream OMCI PDUs (verify against `pon_tm_net_tx` once Stage 3C reaches O5 on a lab OLT).

### 2.5 Verified Optical Connector
- Confirmed from PCB inspection: blue **`SC/UPC`** optical receptacle (`AB2471-...-SU`), so lab testing requires an `SC/UPC` 20 dB fixed male-to-female attenuator and an `SC/UPC — SC/UPC` single-mode simplex patch cord.

### 2.6 Verified Stage 3D Data Path: Shared `pon_tm` BMU/DMA with `zx279128s-eth`
Offline comparison between stock `plat_128s.ko` and OpenWrt's existing `zx279128s-eth` (`target/linux/sanechips/files/drivers/net/ethernet/zte/zx279128s-eth.h` & `zx279128s-main.c`) confirms **both drive the exact same hardware engine** — Stage 3D does **not** need a second conflicting `pon_tm` driver:

- **Already owned & initialized by `zx279128s-eth`**:
  - `ZX_TM_BASE` (`0x92340000`), `ZX_BMU_BASE` (`0x92348000`), `ZX_DMA_BASE` (`0x92350000`), and `ZX_SBRG` bridge (`0x92388000`, where **`bp 0` = PON side**, `bp 1..5` = switch ports `0..4`).
  - `ZX_TM_INT_STATUS` (`+0x100`) / `ZX_TM_INT_MASK` (`+0x104`, bits `[1:0]` = CPU RX queues, masked during NAPI).
  - 16 MiB DMA arena: 4096 × 2048 B buffer pool (`8 MiB`), `tab0`/`tab1` free lists, 8 CPU RX queues (`1024 × 16 B` desc each), TX ring (`1024 × 16 B` desc).
  - Stock `plat_128s.ko` places its BPPE/DMA pool in the same top `38 MiB` reserved DDR window (`pp@5da00000`).
- **Identical 16-byte DMA descriptor format (`desc[0..3]`)**:
  - `desc[0]` bits `[25:20]`: target TM egress queue (`40 + port` for switch ports `0..4`; T-CONT / OMCC queue for GPON upstream).
  - `desc[2]` bits `[22:9]` & `desc[3]` bits `[15:2]`: 14-bit frame length (`len & 0x3fff`).
  - Byte `7` bits `[7:1]` = `(bp & 0x7f) << 1`, byte `8` = `bp >> 7` (BMU buffer pointer index).
  - RX descriptor carries the 12-bit GEM Port ID (`0..4095`) and 5-bit source port/queue field (matching `pon_tm_net_rx`).
- **Stock kernel ↔ userspace split (`gpondrv.ko` + `plat_128s.ko` + `/bin/gpon_omci`)**:
  - Data/OMCI plane: `plat_128s.ko` registers a dedicated **`omci` `net_device`**; `/bin/gpon_omci` exchanges raw frames over `AF_PACKET` (`socket`/`sendto`).
  - Control plane: `gpondrv.ko` (`/dev/gpondrv_dev` ioctls) handles T-CONT, Alloc-ID, GEM port mapping, queue scheduling/shaping, OMCI MSK/enhanced security, and O1–O7/LOS/LOF state events.
- **Stage 3D implementation strategy**: Extend `zx279128s-eth` cleanly to expose:
  1. `pon0` `net_device` wired to bridge port `0` (`ZX_BRPORT` PON side) + GPON T-CONT/GEM queues (replacing `40..44` egress index for upstream).
  2. `omci0` raw-PDU `net_device` tied to `pon0` via `iflink`, carrying raw OMCI PDUs (Baseline `0x0a` 44/48 B, Extended `0x0b` up to 1980 B) via the same TX/RX ring.

### 2.3 Verified Stage 3B GPON MAC, SerDes & IRQ Register Map
All offsets below are byte offsets derived from `asicGlbDb_12xs` (`current_cputype == 3` for `ZX279128S`, base offset `0` from `0x92000000`) and verified live against the F673AV9a (disjoint from `zx279128s-eth`: `0x92000008`, `0x92040018/1c`, `0x921c0000..0x923fffff`):

- **Top-level PON Control / IRQ (`0x92040040..0x9204007f`)**:
  - `0x92040040`: `PON_TOP_INT_STATUS` (bit `0` = GMAC/GPON MAC, bit `1` = EMAC, bit `4` = LP, bit `5` = DG, bit `6` = PHY)
  - `0x92040044`: `PON_TOP_INT_MASK` (`0` = enabled, `1` = masked; live reset `0xffffffff`)
  - `0x92040068` bit `3`: `OPT_POWER_CONFIG` (`1` = optical TX power OFF, `0` = ON; live `0x61a8015c`)
  - Top-level IRQ (`pon@92000000` index `2` for `ZX279128S`): **`GIC_SPI 34` (`0x22`), level-high** (`IRQF_SHARED`)
- **GPON MAC Core (`0x920c0000..0x920d8fff`)**:
  - `0x920c0000`: `PON_INT_STATUS` (W1C, valid bits `0x1ef`; bit `5` = alarm1, bit `6` = alarm0, bit `7` = DS PLOAM ready, bit `8` = event8)
  - `0x920c0004`: `PON_INT_MASK` (`0` = enabled, `1` = masked; live reset `0x00007fff`)
  - `0x920c4000`: `RX_PSA_CFG` (frame delineation: `[6:4]` = M1 (`2`), `[10:8]` = M2 (`5`); reset `0x07d0000c` → init `0x07d0052c`)
  - `0x920c4014`: `RX_ALARM_STATUS` (`[5:0]`; bit `5` = alarm0, bit `4` = alarm1; live `0x30` with no fiber)
  - `0x920c401c`: `RX_FEC_CTRL` (`[6:4]` = enable, `[2:0]` = C/D/E; live `0x40`)
  - `0x920c4024`: `RX_PLOAM_CFG` (`[2:0]=0`, bit `3=1`; live reset `0x08`)
  - `0x920c4038..0x920c4048`, `0x920c4050`: GTC / PSYN / 8K FP / DSYN / superframe counters and diff
  - `0x920c4054..0x920c4060`: FEC corrected bytes/words, uncorrectable words, total words
  - `0x920c4070..0x920c4074`: BIP error value and checked frames
  - `0x920c4084..0x920c408c`: `RX_PLOAM_MSG_W0..W2` (12-byte big-endian DS PLOAM: `onu_id = W0[31:24]`, `msg_id = W0[23:16]`, 10 payload bytes)
  - `0x920c4094`: `RX_PLOAM_FIFO_ST` (bit `0` = `1` when message ready; write `0` to `[1:0]` preserving upper bits to pop/acknowledge)
  - `0x920c409c`, `0x920c40c0..0x920c40d4`: DS PLOAM received / broadcast / ONU-ID / idle / lost-full / CPU / lost-CRC counters
  - `0x920c8040..0x920c8044`: GEM idle / valid counters
  - `0x920d4000`: `ONU_STATE_ID` (`[2:0]` = `O1..O7` state `0..6`, `[23:16]` = ONU ID; live `0x00ff0000` = `O1-Initial`, ID `255`)
  - `0x920d8000` bit `1`: `LASER_TX_FORCE_CLOSE` (`1` = force TX closed; live `0x00000002`)
  - `0x920d8040`: `SERIAL_NUM` (32-bit)
- **SerDes (`0x9fe00000..0x9fe000ff`)**:
  - `0x40` bit `31`: error counter reset (`0 → 1` pulse)
  - `0x60`/`0x64`: error counter `(r64 << 16) | (r60 >> 16)`
  - `0x68` bit `4`: `RX_READY` (live `1`)
  - `0x70` bit `24`: `PLL_LOCK` (live `1`)
  - U-Boot initializes GPON SerDes PLL (`top_crm+0x2c = 0x15525460`, `pll_lock=1`, `rx_ready=1`, `err_cnt=0`).

### 2.4 Clean-Room Driver: `zx279128s-gpon-rx` (Stage 3B)
- Located in `drivers/zx279128s-gpon-rx/`; auto-loads on boot and binds to `gpon-rx@920c0000` (`GIC_SPI 34`, level-high) with a `50 ms` `delayed_work` polling fallback if no DT IRQ is present.
- Strictly enforces both hardware TX kill bits (`0x92040068` bit `3` and `0x920d8000` bit `1`) on probe and during `rx_init`, on top of `gpio3.2` LOW and `GN25L95` `A2h[0x6e]` bit `6` (`TX_DISABLE`).
- Sysfs telemetry under `/sys/bus/platform/drivers/zx279128s-gpon-rx/920c0000.gpon-rx/`:
  - `summary`, `serdes`, `tx_kill`, `regs` (read-only)
  - `ploam_fifo_raw` (non-destructive peek of FIFO ready flag + `W0..W2`)
  - `ploam_log` (64-entry ring buffer decoding ITU-T G.984.3 DS PLOAM message types)
  - `serdes_err_reset`, `clear_ploam_log` (write `1`)
- **Verified live on Slot 0 (Stage 3B persistent boot, zero fiber attached)**:
  - `sysupgrade -F -n` flashed cleanly (`mtd6`/`mtd7` read-back SHA256 exact match) and rebooted autonomously via `syscon-reboot` in ~32 s.
  - Bound to `920c0000.gpon-rx` on `GIC_SPI 34` (`GIC-0 66 Level`): `irq_cnt=1 a0=1 a1=1 e8=0 last_int_stat=0x00000060` (fired once for initial LOS+LOF alarm transition, W1C-cleared cleanly, zero IRQ storm).
  - `pll_lock=1 rx_ready=1 serdes_err=0 rx_init=1 onu_state=0(O1-Initial) onu_id=255 opt_pwr_off=1 tx_force_close=1`.
  - `rx_psa_cfg=0x07d0052c`, `rx_alarm=0x00000030` (`b5=1, b4=1`), `rx_fec_ctrl=0x00000040`, `rx_ploam_cfg=0x00000008`, `ploam_fifo_st=0x00000000`.
  - `GN25L95` DDM intact (`chip_id=0xa3 ready=0xde temp_mC=30140 vcc_mV=3221 status=0x40`), `gpio-2` (`op-txpower-off`) `out lo`, Ethernet `0% loss`.

---

### 2.7 Verified Stage 3C Register Map & Live Reset Readback (TX Still Locked OFF)
Derived from `asicGlbDb_12xs` (`zte_gpon_12x_12xs.ko`, byte offsets relative to `ZX_GPON_MAC_BASE = 0x920c0000`) and exposed **read-only** via `/sys/bus/platform/drivers/zx279128s-gpon-rx/920c0000.gpon-rx/stage3c_regs`:

| Offset | Name | Purpose | Live Reset Value (TX OFF) |
| --- | --- | --- | --- |
| `0x080d0` / `0x080e4` | `AES_KEY_SHADOW` / `SWITCH_TIME` | Downstream AES key shadow & switch timer (`[29:0]`) | — |
| `0x0c000` | `AES_GEM_INIT` | AES/GEM submodule init (`[1:0]`) | — |
| `0x10000` | `OMCI_PORT_CFG` | `[31:20]` 12-bit OMCC GEM Port ID, bit `1` drop | `port_id=0 drop=0` |
| `0x10004` / `0x10008` | `GEM_ETH_FRAME_LEN` / `GEM_OMCI_FRAME_LEN` | `[13:0]` max / `[23:16]` min frame length | `0x000007f0` / `0x000e07a8` |
| `0x10040` / `0x10044` / `0x10050` | `RX_ETH_OK` / `FCS_ERR` / `RX_OMCI_OK` | RX frame integrity counters | `0` / `0` / `0` |
| `0x14004` / `0x14008` | `TX_RAND_DELAY_VAL` / `EN` | Serial-number state random delay (`[7:0]` / bit `0`) | `0` / `0` |
| `0x14010` | `RESPONSE_TIME` | ONU response time (`[13:0]`) | `5598` |
| `0x14014` / `0x14024` | `RX_EQD` / `PRE_EQD` | Equalization / pre-equalization delay (`[23:0]`) | `0` / `0` |
| `0x14100..0x14114`, `0x14400` | `ALLOC_*` / `ALLOC_BWMAP` | BWmap received, CRC/cfg err, miss, dis-TX, full | all `0` |
| `0x18040..0x18044` | `SERIAL_NUM_W0..W1` | 8-byte GPON SN / const SN PLOAM words | `0` / `0` |
| `0x18048` | `TX_PLOAM_FREE` | Upstream PLOAM FIFO free status | `0` |
| `0x180d4..0x180e0` | `TX_PREAMBLE` / `TX_DELIM` | Burst preamble & delimiter pattern/length | `0xaa:00202080` / `len=2,0x0b5983` |
| `0x181dc` / `0x18258` / `0x182f8` | `TX_BURST` / `TCNT_BW` / `EOP_ERR` | Upstream burst & allocated BW counters | `0` / `0` / `0` |
| `0x1c020..0x1c024` | `US_AES_CTRL` / `FORCE` | Upstream AES key switch / force enable | — |
| `0x1c0a4..0x1c0a8` | `TX_GEM_FRAMES` / `BYTES` | Upstream GEM counters | `0` / `0` |
| `0x1c440` | `STATIC_TCONT` | Packed 5-bit static T-CONT IDs | `0x00010203` |
| `0x1c480` / `0x1c4c0` | `TX_TCONT_SDU` / `GEM` | Per-T-CONT upstream counters | `0` / `0` |

### 2.8 Live `"xpon"` Generic Netlink v1 + `pon0` / `omci0` Verification
`drivers/zx279128s-gpon-rx/src/zx279128s-gpon-genl.c` and `zx279128s-gpon-net.c` implement the complete upstream `pbs05/openwrt-pon-userspace` control/sysfs skeleton (with `gn25l95-ddm` exporting read-only `gn25l95_read_sff8472` via `EXPORT_SYMBOL_GPL`):

- **Netdevs (`pon0` / `omci0`, carrier strictly OFF until Stage 3C O5)**:
  - `pon0` (`ifindex=6` on cold boot, `ARPHRD_ETHER`, `mtu=1500`) exposes `/sys/class/net/pon0/xpon/`:
    - `data_path` (RW: validates `alloc_id:gem_id:vlan_id:pbit_hex[:mcast]`, accepts `clear`, returns `-EAGAIN` while waiting for O5/Alloc-ID)
    - `service_ready` (RW: rejects `1` with `-EAGAIN` when `data_path` is unconfigured)
    - `omci_msk` (WO `0200`: requires exactly 32 hex chars / 16-byte MSK, never logs key)
    - `active_serial_number` (RO: `none` when `0x920d8040/44` are zero)
  - `omci0@pon0` (`ARPHRD_NONE`, `IFF_POINTOPOINT | IFF_NOARP`, `mtu=1980`, `iflink == pon0.ifindex`) validates Baseline (`0x0a`, 44/48 B) and Extended (`0x0b`, ≤1980 B) OMCI PDUs and drops cleanly while carrier is OFF.
- **Generic Netlink `"xpon"` v1** (verified live across cold soft reboot with `tools/xpon_probe.c`, `gn25l95_ddm` auto-loading before `zx279128s_gpon_rx`):
  - `GET_LINE(pon0.ifindex)` → `mode=1 (gpon)`, `active_mode=1 (gpon)`; wrong `ifindex` → `-ENODEV` (`-19`).
  - `SET_LINE(mode=2)` (XG-PON) → `-EOPNOTSUPP` (`-95`); `SET_LINE(mode=1)` (GPON) → `0`.
  - `GET_STATUS(pon0.ifindex)` returns all 5 nested groups including live **SFF-8472 `FRONTEND` telemetry**: `error=0`, `calibration=loaded`, `tx_gate_enabled=0`, `temp_8472=7716 (30.14 C)`, `vcc_8472=32292 (3.2292 V)`, `tx_bias_8472=0`, `tx_pwr_8472=0`, `rx_pwr_8472=0`, `sync_losses=1`.
  - `upstream_tx_armed=0`, `onu_state=o1`, `lifecycle=rx-only-locked`.

## 3. Target `pbs05/ponwrt` Integration Contract (Verified Upstream ABI)

Inspection of `pbs05/openwrt-pon-drivers` and `pbs05/openwrt-pon-userspace` confirms two key facts:
- Upstream `airoha-xpon` currently supports XG-PON and 10G-EPON only (`GPON` is marked unimplemented for lack of compatible hardware), though `AIROHA_XPON_MODE_GPON = 1` is already reserved in the netlink enum.
- Upstream userspace (`airoha-pond` `0.3.0`, `airoha-ponctl` `0.2.0`, `luci-app-pon` `0.1.0`, `airoha-pon-debug` `0.1.0`, `luci-app-iptv`) is **cleanly decoupled from Airoha silicon** and expects only **three standard Linux interfaces** from the SoC driver:

1. **`omci0` raw-PDU `net_device`** (`ARPHRD_NONE`, `IFF_POINTOPOINT | IFF_NOARP`, `hard_header_len = 0`, `mtu = 1980`, `ndo_get_iflink()` returning `pon0->ifindex`):
   - Userspace opens `AF_PACKET` / `SOCK_RAW` / `ETH_P_ALL` with `PACKET_IGNORE_OUTGOING`.
   - Frames start at the OMCI Transaction Correlation ID high byte (`device_id = 0x0a` Baseline 44/48 B; `0x0b` Extended `10 + be16[8..9]` B).
   - Carrier stays OFF until `O5` + OMCC activation.
2. **Sysfs attributes under `/sys/class/net/<pon0>/xpon/`** (located via `omci0`'s `iflink` parent):
   - `data_path` (RW): accepts `clear\n` or `alloc_id:gem_id:vlan_id:pbit_hex[:mcast]` mappings; returns `configured=1 path=...` on read, or `-EAGAIN` while waiting for PLOAM `Assign_Alloc-ID`.
   - `service_ready` (WO): `0\n` / `1\n`.
   - `omci_msk` (WO): 32 lowercase hex chars + `\n` (16-byte Master Session Key).
   - `active_serial_number` (RO): 16 lowercase hex chars or `none`.
3. **Generic Netlink family `"xpon"` v1** (`GET_LINE`, `SET_LINE`, `GET_STATUS`):
   - Attributes: `IFINDEX`, `MODE`, `ACTIVE_MODE`, nested `LINE`, `FRONTEND`, `REGISTRATION`, `DATAPATH`, and `COUNTERS`.
   - Existing `gn25l95-ddm` + `zx279128s-gpon-rx` already supply nearly all `FRONTEND` (temp/Vcc/bias/tx/rx/tx-gate), `LINE`, `REGISTRATION` (`onu_state`, `onu_id`), and `COUNTERS` fields.

In Stage 3E, building a thin `zx279128s-xpon` shim implementing those 3 interfaces lets us reuse `airoha-ponctl` / `luci-app-pon` directly, and either patch `gpon` mode into `airoha-pond` (which already declares `xgpon`/`xgspon` in UCI) or pair it with a slim GPON OMCI daemon.

---

## 4. Phased Implementation Plan

| Stage | Goal | Laser TX (`gpio3 2`) | Lab OLT Needed? |
| --- | --- | --- | --- |
| **3A** | Disassemble `zx_i2c_probe` (`0x9a102000`) & write Linux 6.18 `i2c-zx279128s.c` + read-only `gn25l95-ddm` hwmon/sysfs driver | **OFF** | No (verify live on board!) |
| **3B** | Disassemble `serdes@9FE00000` init & `OnuGlbReg` mapping; implement RX-only `O1 → O2/O3` sync & PLOAM RX sniffer | **OFF** | Optical splitter / test downlink |
| **3C** | Burst-mode TX, EqD ranging, `O1 → O5`, `AllocID`/`T-CONT`/`GEM`, `hw_power_optx_set` with watchdog/kill-switch | Enabled *only* in lab | **YES (isolated OLT + attenuator)** |
| **3D** | `npp`/`tm`/`pp` GEM ↔ `pon0` netdev (so OpenWrt `pppoe` dials natively on `pon0.<VLAN>`) | Lab → Live after soak | **YES** |
| **3E** | Userspace OMCI (`ponwrt` / `OpenXpon` adapter) + `luci-app-pon` status/DDM UI | Lab → Live | **YES** |

## Immediate Next Coding Step (Stage 3A)
1. Disassemble `zx_i2c_probe`, `zx_i2c_xfer`, and `zx_i2c_isr` in local `vendor_vmlinux` to obtain the exact `0x9a102000` register map (`0x40` bytes).
2. Add `i2c-zx279128s.c` + `gn25l95-ddm` (read-only) + `syscon-reboot` (already committed in DTS!) in the next Phase 3A OpenWrt build, and verify live I²C probe (`0x50`/`0x51`) + `GN25L95` chip ID (`0xD1 > 0xA2`) + temperature/Vcc DDM telemetry on the real F673AV9a while `OP_TXPOWER_ON` stays strictly LOW.
