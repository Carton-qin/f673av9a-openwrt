# OpenWrt for ZTE ZXHN F673AV9a (ZX279128S)

Experimental OpenWrt (`sanechips` target, Linux 6.18) bring-up repository for the **ZTE ZXHN F673AV9a** (HW V9.0, China Mobile GPON ONT).

## Hardware Verified on Live Board
- **SoC**: Sanechips / ZTE `ZX279128S` (`cpuid=27912810`, dual Cortex-A9 @ 1 GHz)
- **RAM**: 512 MiB DDR3 (`SK hynix H5TQ4G63EFR-RDC`, `0x40000000..0x5fffffff`, top 38 MiB reserved for PP)
- **Flash**: 256 MiB 3.3V Micron SPI-NAND (`ID 2c-24-2c`, 128 KiB eraseblock, 2 KiB page, 128 OOB, 0 bad blocks)
- **Ethernet**: 4× integrated GbE PHYs (`MDIO 0x0a..0x0d`, `OUI 0x212E54`, `Model 0x03`, `Rev 0x01`)
- **Wi-Fi**: 2.4 GHz `MT7603EN` (verified on PCB); 5 GHz under heatsink (TBD via `lspci`)
- **Bootloader**: `U-Boot 2021.01 (V2.2.0P2N19)`, **Non-Secure Boot**, interactive UART0 (`115200 8N1`)

## UART Pinout (`X2`, 3.3V Logic, `115200 8N1`)
Counting from bottom square pad `1`:
1. `VCC` (3.3V — **DO NOT CONNECT**)
2. `TX` (connect to USB-TTL `RXD`)
3. `RX` (connect to USB-TTL `TXD`)
4. `GND` (connect to USB-TTL `GND`)

## Phase 1: Safe RAM-Boot `initramfs` (Zero Flash Writes)
All 12 non-overlapping SPI-NAND partitions covering `0x00000000..0x10000000` are marked `read-only;` in Phase 1.
The `initramfs` image uses `uImage-ramboot` load/entry address `0x48008000` so it never collides with U-Boot Ethernet DMA buffers (`0x41000000` / `0x41800000`).

### Booting from U-Boot (after build artifact downloaded)
1. On macOS/Linux:
   ```bash
   sudo python3 tools/tftp_serve.py f673av9a-initramfs.uImage
   ```
2. In U-Boot (`=>`):
   ```text
   setenv ipaddr 192.168.100.250
   setenv serverip 192.168.100.102
   tftpboot 0x4c000000 f673av9a-initramfs.uImage
   bootm 0x4c000000
   ```
3. Once booted, dump all 256 MiB of Flash read-only over Ethernet before attempting any Flash writes.

## Roadmap
- **Phase 1**: RAM-boot `initramfs`, verify serial/Ethernet/SPI-NAND/PCIe/USB, full 256 MiB backup, identify 5G Wi-Fi ID & extract vendor DTB/GPIO/`.ko` modules.
- **Phase 2**: Persistent dual-slot OpenWrt (`kernel1` @ `0x01a00000`, keeping stock `kernel2` @ `0x03a00000` untouched) with verified `0x140` header packer, `MT7603EN` + 5G Wi-Fi drivers, LEDs/keys, and PPE/IDM offload.
- **Phase 3 (PonWrt research)**: Analyze vendor PON `.ko` modules & OMCI stack to evaluate GPON/OMCI integration following `pbs05/openwrt-pon-userspace` / `OpenXpon` architecture.

## Credits
- `Zlion-Y/openwrt-sanechips-mirror` (`pr-zte-zxhn-h3600`, OpenWrt PR #25469 by Navid Ghahremani)
- `Zlion-Y/zte-e2631-openwrt` & `JingAr87/fantastic-goggles` (F6600P)
- `pbs05/ponwrt` (PonWrt userspace/LuCI architecture reference)
