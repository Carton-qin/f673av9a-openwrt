# Stage 3 Notes: PonWrt & Native GPON Feasibility on ZTE ZXHN F673AV9a

This document records the optical/PON hardware and vendor firmware assets discovered during Phase 1/2 bring-up on the **ZTE ZXHN F673AV9a** (`ZX279128S`, HW V9.0, `vid = 0x67` / `103`, stock SW `V2.2.0P2N3` / `V2.2.0P1T11`) and assesses what is required for native GPON/OMCI support (cf. `pbs05/ponwrt` / `OpenXpon`).

## Current Support Status
- **Supported in Phase 2 OpenWrt**: Dual-slot persistent OpenWrt 6.18.55 on Slot 0 (`kernel1`), Ethernet WAN **PPPoE dialing** (`ppp`, `ppp-mod-pppoe`, `luci-proto-ppp`), dual-band Wi-Fi (`MT7603EN` + `MT7663EN/MT7613`), USB 3.0, LEDs/polled buttons, LuCI (`zh_cn`), and safe slot switching (`f673-fwslot`).
- **Not yet supported in OpenWrt**: Native **GPON optical registration / OLT ranging / OMCI stack**. The optical laser TX rail (`OP_TXPOWER_ON`, `<&gpio3 2>`) is deliberately held LOW/OFF via `gpio-hog` in OpenWrt.
- **Workaround / Fallback**: Stock China Mobile firmware `V2.2.0P2N3` remains untouched and read-only in **Slot 1 (`kernel2` @ `0x03a00000`)** alongside `osgi2` (`0x08c00000`). Users who need live GPON uplink can switch back with `f673-fwslot switch stock && reboot`.

## Discovered Optical / PON Hardware & Firmware Assets
- **BOSA-on-Board IC**: Semtech **`GN25L95`** (GPON burst-mode laser driver & limiting amplifier).
- **Per-unit calibration blob**: `/tagparam/bob_GN25L95_gpon.bin` (`1028` bytes, inside read-only `tagparam` JFFS2 partition @ `0x00600000`). Do **not** publish personal calibration blobs.
- **Vendor rootfs (`mtd7_kernel2.bin` JFFS2 @ `0x3c0000`) PON entries**:
  - `bob_dev`, `optical_dev`, `optpower`, `eoptpower`
  - `gpondrv_dev`, `ztegpon_dev`, `epondrv_dev`
  - `gponcfg`, `gponcfg_jc`
  - Built-in BOB profile matrix includes `BOB_GN25L95_GPON_ZX279128S_*.bin` and `BOB_ZX279511_GPON_ZX279128S_*.bin` (65 optical/PON dirents total).
- **Vendor Linux 4.19 DTS nodes** (`fdt@128s`):
  - `serdes@9FE00000` (`compatible = "zte,zx27912x-pon-serdes"`, `reg = <0x9fe00000 0x100000>`)
  - `pon@92000000` (`compatible = "zte,zx27912x-pon"`, spans PON MAC/CRM/SerDes registers, 4 GIC IRQs: `0x1e`, `0x1c`, `0x22`, `0x23`)
  - `npp@921c0000` (`compatible = "zte,zx279128s-npp"`)
  - `sw@92300000` (`compatible = "zte,zx279127-sw"`)
  - `tm@92340000` (Traffic Manager / queues)
  - `pp@92380000` (Packet Processor — top 38 MiB RAM `0x5da00000..0x5fffffff` reserved)
  - `idm@921c8000` (Interface/DMA manager)
- **Optical TX power enable GPIO**: `OP_TXPOWER_ON` = flat GPIO `50` (`<&gpio3 2>`, stock init `0` = OFF).

## Why Native GPON Cannot Run Directly on OpenWrt Today
1. **No open-source `ZX279128S` PON/SerDes/OMCI kernel driver exists**: `pon@92000000`, `serdes@9FE00000`, `npp@921c0000`, and `tm@92340000` are driven purely by ZTE's closed-source Linux 4.19 kernel modules / userspace daemons.
2. **ABI & kernel gap**: Stock modules target Linux 4.19 (with vendor netdev/switch/PP/TM hooks); OpenWrt `sanechips` runs mainline-style Linux 6.18.
3. **Comparison with PonWrt (`pbs05/ponwrt`)**:
   - PonWrt integrates userspace OMCI/PLOAM/web management on platforms that already have a working PON/MAC/BOSA kernel driver (e.g., Lantiq/MaxLinear Falcon, Realtek, or vendor SDK kernels).
   - Porting PonWrt's **LuCI/userspace layer** onto `F673AV9a` is straightforward once a low-level kernel driver (`zx279128s-serdes`, `zx279128s-gpon`, GEM/T-CONT bridge into `gmac`/`npp`, `GN25L95` I2C calibration loader) exists.
4. **Live optical testing prerequisite**: Validating PLOAM states (O1–O5), burst-mode laser timing, dying-gasp, and OMCI provisioning requires a real fiber uplink or lab GPON OLT with strict optical safety controls (rogue ONU prevention!).

## Recommended Path for Future Stage-3 Work
See the full clean-room register/module breakdown and Stage 3A–3E roadmap in [zx279128s-gpon-architecture.md](zx279128s-gpon-architecture.md).

1. Keep Slot 1 (`kernel2`) intact as a live reference and fallback.
2. Extract and document the `GN25L95` I2C init sequence and `serdes@9FE00000` register programming from the offline vendor backup (`bob_dev`, `optical_dev`, `gpondrv_dev`).
3. Prototype a read-only optical telemetry driver (RX/TX power, bias current, temperature, LOS/LOF status) **before** ever asserting `OP_TXPOWER_ON`.
4. Only after RX/O1–O5/GEM framing works in a controlled OLT lab, evaluate binding `pbs05/ponwrt` or `OpenXpon` userspace OMCI on top.
