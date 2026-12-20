#!/usr/bin/env python3
"""
One-shot Phase 1 RAM-boot + full 256 MiB read-only backup helper for F673AV9a.
- Catches U-Boot autoboot (if board was just power-cycled) or uses existing `=>` prompt.
- Uploads f673.uImage to 0x4c000000 via YMODEM-1K @ 460800 (no sudo/TFTP needed).
- Verifies exact CRC32 in RAM before booting.
- Copies the appended DTB (0x26dd bytes) to 0x48000000 so U-Boot 2021.01 bootm succeeds
  without hitting "FDT and ATAGS support not compiled in".
- Logs the full Linux 6.18.55 boot output to openwrt_ramboot.log.
"""
import os, select, struct, sys, time, zlib

sys.path.insert(0, os.path.dirname(__file__))
import ymodem_send as ym

PORT = '/dev/cu.usbserial-1130'
LOAD_ADDR = 0x4C000000
FDT_ADDR = 0x4D000000  # Clear of both loaded uImage (0x4c000000..0x4c7a2000) and kernel (0x48008000+)


def ensure_uboot_prompt(port: str, timeout: float = 300.0) -> None:
    fd = ym.open_serial(port, 115200)
    try:
        # First see if we're already at `=>`
        ym.write_all(fd, b'\r')
        d = ym.drain(fd, 0.8)
        if b'=>' in d:
            print('Already at U-Boot prompt!', flush=True)
            return
        print(f'Waiting up to {int(timeout)}s for power-cycle to catch U-Boot autoboot...', flush=True)
        buf = bytearray()
        end = time.time() + timeout
        while time.time() < end:
            r, _, _ = select.select([fd], [], [], 0.3)
            if r:
                chunk = os.read(fd, 4096)
                if chunk:
                    buf.extend(chunk)
                    if len(buf) > 4096:
                        del buf[:-4096]
                    sys.stdout.write(chunk.decode('latin-1', errors='replace'))
                    sys.stdout.flush()
                    if b'Hit any key' in buf or b'stop autoboot' in buf:
                        # Send space/enter (NEVER '1', which triggers upgrade menu)
                        for _ in range(5):
                            ym.write_all(fd, b' ')
                            time.sleep(0.05)
                        ym.write_all(fd, b'\r')
                        tail = ym.drain(fd, 1.5)
                        sys.stdout.write(tail.decode('latin-1', errors='replace'))
                        sys.stdout.flush()
                        if b'=>' in tail:
                            print('\nCaught U-Boot prompt!', flush=True)
                            return
                        buf.clear()
        raise RuntimeError('Timed out waiting for U-Boot prompt')
    finally:
        os.close(fd)


def run(uimage_path: str, log_path: str, baud: int = 460800, wait_timeout: float = 300.0) -> None:
    data = open(uimage_path, 'rb').read()
    exp_crc = zlib.crc32(data) & 0xFFFFFFFF
    dtb_off = data.rfind(b'\xd0\x0d\xfe\xed')
    if dtb_off < 64:
        raise RuntimeError('No appended DTB (d00dfeed) found in uImage')
    dtb_sz = struct.unpack('>I', data[dtb_off + 4:dtb_off + 8])[0]
    dtb_src = LOAD_ADDR + dtb_off

    print(f'uImage: {len(data)} bytes (0x{len(data):x}), crc32={exp_crc:08x}')
    print(f'DTB:    off=0x{dtb_off:x} (src=0x{dtb_src:x}), size=0x{dtb_sz:x} ({dtb_sz} bytes)')

    ensure_uboot_prompt(PORT, wait_timeout)

    t0 = time.time()
    out = ym.ymodem_send(PORT, f'0x{LOAD_ADDR:x}', uimage_path, 115200, baud)
    print(f'YMODEM done in {time.time() - t0:.1f}s: {out.strip()}', flush=True)

    fd = ym.open_serial(PORT, 115200)
    try:
        ym.drain(fd, 0.2)
        ym.write_all(fd, f'crc32 0x{LOAD_ADDR:x} 0x{len(data):x}\r'.encode())
        crc_out = ym.drain(fd, 4.0).decode('latin-1', errors='replace')
        print('CRC check:', crc_out, flush=True)
        if f'{exp_crc:08x}' not in crc_out.lower():
            raise RuntimeError(f'CRC32 mismatch! expected {exp_crc:08x}')

        cmds = [
            'setenv bootargs console=ttyAMA0,115200n8 earlyprintk=pl011,0x94404000',
            f'cp.b 0x{dtb_src:x} 0x{FDT_ADDR:x} 0x{dtb_sz:x}',
            f'fdt addr 0x{FDT_ADDR:x}',
            f'bootm 0x{LOAD_ADDR:x} - 0x{FDT_ADDR:x}',
        ]
        with open(log_path, 'wb') as f:
            for c in cmds:
                ym.write_all(fd, (c + '\r').encode())
                if c.startswith('bootm'):
                    break
                resp = ym.drain(fd, 1.0)
                f.write(resp); f.flush()
                sys.stdout.write(resp.decode('latin-1', errors='replace'))
                sys.stdout.flush()

            t1 = time.time()
            while time.time() - t1 < 55:
                r, _, _ = select.select([fd], [], [], 0.5)
                if r:
                    d = os.read(fd, 4096)
                    if d:
                        f.write(d); f.flush()
                        sys.stdout.write(d.decode('latin-1', errors='replace'))
                        sys.stdout.flush()
            # Press Enter to bring up OpenWrt ash prompt
            ym.write_all(fd, b'\r')
            tail = ym.drain(fd, 3.0)
            f.write(tail); f.flush()
            sys.stdout.write(tail.decode('latin-1', errors='replace'))
            sys.stdout.flush()
    finally:
        os.close(fd)


if __name__ == '__main__':
    if len(sys.argv) < 3:
        print(f'Usage: {sys.argv[0]} <f673.uImage> <openwrt_ramboot.log> [baud] [wait_timeout_s]')
        sys.exit(1)
    run(
        sys.argv[1],
        sys.argv[2],
        int(sys.argv[3]) if len(sys.argv) > 3 else 460800,
        float(sys.argv[4]) if len(sys.argv) > 4 else 300.0,
    )
