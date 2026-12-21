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
- **Remaining unknowns (must be extracted from `plat_128s.ko` & `zte_gpon_12x_12xs.ko` callback registration before writing Stage 3B/3C)**:
  - Exact `zteGponAsicOnuGlbRegRead`/`Write` callback implementation & byte base offset (registered at init by `plat_128s.ko` or `zte_gpon_12x_12xs.ko`).
  - Exact `serdes@9FE00000` PLL / CDR / burst-mode init sequence (`plat_128s.ko` + `serdes_rx_ready`).
  - Exact `pon_tm` BMU/DMA ring descriptor format linking GEM frames to the CPU `gmac` netdev.

---

## 3. Target `pbs05/ponwrt` Integration Contract

Upstream PonWrt splits cleanly into two feeds:
- **`pbs05/openwrt-pon-drivers`**: `airoha-pon-frontends`, `airoha-xpon` (currently Airoha AN7581/AN7583 only).
- **`pbs05/openwrt-pon-userspace`**:
  - `airoha-pond` (`0.3.0`) — OMCI & OAM protocol agent
  - `airoha-ponctl` (`0.2.0`) — line configuration and status CLI
  - `airoha-pon-debug` (`0.1.0`) — capture and diagnostics
  - `luci-app-pon` (`0.1.0`) — LuCI PON status & board identity editor
  - `luci-app-iptv` (`0.1.0`) — IPTV bridge helper

Because `ponwrt` currently targets Airoha (`airoha-xpon`), integrating ZX279128S means either:
1. Implementing a thin **ZX279128S kernel shim** matching the character/netlink/sysfs ABI expected by `airoha-pond`/`ponctl` (or upstreaming a SoC-neutral `xpon` frontend abstraction), OR
2. Pairing our `zx279128s-gpon` kernel driver with an open-source OMCI daemon (e.g., `OpenXpon` / `omcid`) and a slim `luci-app-pon` backend.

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
