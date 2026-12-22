#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""
Safe Slot 0 flasher for ZTE ZXHN F673AV9a (runs from live Phase 2 initramfs over SSH).

Safety guarantees:
  1. Verifies factory.bin locally (0x140 magic, CMCC_K419, header/payload CRC32, SquashFS magic).
  2. Verifies remote /proc/mtd partition names & exact byte sizes before touching flash.
  3. Refuses to touch u-boot, tagparam, wlan, usercfg, middleware, kernel2 (Stock Slot 1),
     osgi2, plugin_data, or reserved (all kernel-enforced read-only in DTS).
  4. Uploads factory.bin to /tmp/factory.bin and verifies remote SHA256 == local SHA256.
  5. Writes kernel (mtd6) and rootfs (mtd7), reads both back, and verifies SHA256 byte-for-byte.
     Leaving the tail of mtd7 erased lets mtdsplit_squashfs auto-format a clean JFFS2 overlay.
     Legacy osgi1 (mtd9) is only erased if still labeled "rootfs_data".
  6. ONLY after steps 4-5 succeed, runs `f673-fwslot switch 0` (preserving USERNAME/USERPASSWD).
"""
import argparse
import hashlib
import os
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(__file__))
import pack_f673av9a as pf

EXPECTED_MTD = {
    "mtd0": (0x00200000, "u-boot"),
    "mtd1": (0x00400000, "others"),
    "mtd2": (0x00400000, "tagparam"),
    "mtd3": (0x00400000, "wlan"),
    "mtd4": (0x00800000, "usercfg"),
    "mtd5": (0x00400000, "middleware"),
    "mtd6": (0x00500000, "kernel"),
    "mtd7": (0x01B00000, "rootfs"),
    "mtd8": (0x02000000, "kernel2"),
    "mtd9": (0x03200000, "osgi1"),
    "mtd10": (0x03200000, "osgi2"),
    "mtd11": (0x04100000, "plugin_data"),
    "mtd12": (0x00100000, "reserved"),
}

EXPECTED_MTD_LEGACY = dict(EXPECTED_MTD, mtd9=(0x03200000, "rootfs_data"))
EXPECTED_MTD_SPLIT = {
    "mtd0": (0x00200000, "u-boot"),
    "mtd1": (0x00400000, "others"),
    "mtd2": (0x00400000, "tagparam"),
    "mtd3": (0x00400000, "wlan"),
    "mtd4": (0x00800000, "usercfg"),
    "mtd5": (0x00400000, "middleware"),
    "mtd6": (0x00500000, "kernel"),
    "mtd7": (0x01B00000, "rootfs"),
    "mtd9": (0x02000000, "kernel2"),
    "mtd10": (0x03200000, "osgi1"),
    "mtd11": (0x03200000, "osgi2"),
    "mtd12": (0x04100000, "plugin_data"),
    "mtd13": (0x00100000, "reserved"),
}


def ssh_cmd(host: str, cmd: str, stdin_bytes: bytes | None = None, check: bool = True) -> subprocess.CompletedProcess:
    return subprocess.run(
        [
            "ssh",
            "-o", "ConnectTimeout=10",
            "-o", "StrictHostKeyChecking=no",
            "-o", "UserKnownHostsFile=/dev/null",
            f"root@{host}",
            cmd,
        ],
        input=stdin_bytes,
        capture_output=True,
        check=check,
    )


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="192.168.100.250")
    ap.add_argument("--image", required=True)
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()

    data = open(args.image, "rb").read()
    if not pf.verify_image(data, args.image):
        raise SystemExit("ABORT: local factory.bin failed header/CRC verification")
    if data[0x500000:0x500004] != b"hsqs":
        raise SystemExit("ABORT: missing SquashFS magic at 0x500000")

    total_sz = struct.unpack_from("<I", data, 0x58)[0]
    if total_sz != len(data) or total_sz > 0x2000000 or total_sz % 0x20000 != 0:
        raise SystemExit(f"ABORT: unexpected image size {len(data)} vs header {total_sz}")

    kernel_part = data[:0x500000]
    rootfs_part = data[0x500000:total_sz]
    full_sha = sha256_hex(data)
    kern_sha = sha256_hex(kernel_part)
    root_sha = sha256_hex(rootfs_part)
    rootfs_blocks = len(rootfs_part) // 0x20000

    print(f"Image   : {args.image} ({total_sz} B = {total_sz / 1048576:.2f} MiB)")
    print(f"  full  : {full_sha}")
    print(f"  kernel: {kern_sha} (5 MiB)")
    print(f"  rootfs: {root_sha} ({len(rootfs_part)} B, {rootfs_blocks} blocks)")

    # 1. Verify remote /proc/mtd layout strictly
    mtd_txt = ssh_cmd(args.host, "cat /proc/mtd").stdout.decode()
    print("Remote /proc/mtd:\n" + mtd_txt.strip())
    found = {}
    for line in mtd_txt.splitlines()[1:]:
        parts = line.split()
        dev = parts[0].rstrip(":")
        sz = int(parts[1], 16)
        name = parts[3].strip('"')
        found[dev] = (sz, name)
    found_no_split = {k: v for k, v in found.items() if not (k == "mtd8" and v[1] == "rootfs_data")}
    if found not in (EXPECTED_MTD, EXPECTED_MTD_LEGACY) and found_no_split != EXPECTED_MTD_SPLIT:
        raise SystemExit(f"ABORT: /proc/mtd mismatch!\nexpected={EXPECTED_MTD}\ngot={found}")
    print("Partition map check: PASS")

    if args.dry_run:
        print("DRY RUN complete — no flash writes performed.")
        return 0

    # 2. Upload image to /tmp/factory.bin & verify remote SHA256
    print("Uploading factory.bin to /tmp/factory.bin...")
    ssh_cmd(args.host, "cat > /tmp/factory.bin", stdin_bytes=data)
    rem_sha = ssh_cmd(args.host, "sha256sum /tmp/factory.bin | awk '{print $1}'").stdout.decode().strip()
    if rem_sha != full_sha:
        raise SystemExit(f"ABORT: upload SHA256 mismatch! local={full_sha} remote={rem_sha}")
    print("Remote upload SHA256: PASS")

    # 3. Write & read-back verify kernel (mtd6, 5 MiB)
    print("Erasing & writing mtd6 (kernel, 5 MiB)...")
    res = ssh_cmd(
        args.host,
        "mtd erase kernel && dd if=/tmp/factory.bin bs=131072 count=40 | mtd write - kernel && sync && sha256sum /dev/mtd6 | awk '{print $1}'",
    )
    rb_kern = res.stdout.decode().strip().splitlines()[-1]
    print(f"mtd6 readback SHA256: {rb_kern}")
    if rb_kern != kern_sha:
        raise SystemExit(f"ABORT: mtd6 readback SHA256 mismatch! expected={kern_sha} got={rb_kern}")
    print("mtd6 write + readback verify: PASS")

    # 4. Write & read-back verify rootfs (mtd7, rootfs_blocks x 128 KiB)
    print(f"Erasing & writing mtd7 (rootfs, {rootfs_blocks} blocks)...")
    res = ssh_cmd(
        args.host,
        f"mtd erase rootfs && dd if=/tmp/factory.bin bs=131072 skip=40 count={rootfs_blocks} | mtd write - rootfs && sync && dd if=/dev/mtd7 bs=131072 count={rootfs_blocks} 2>/dev/null | sha256sum | awk '{{print $1}}'",
    )
    rb_root = res.stdout.decode().strip().splitlines()[-1]
    print(f"mtd7 readback SHA256: {rb_root}")
    if rb_root != root_sha:
        raise SystemExit(f"ABORT: mtd7 readback SHA256 mismatch! expected={root_sha} got={rb_root}")
    print("mtd7 write + readback verify: PASS")

    # 5. Keep osgi1 untouched when using auto-split rootfs_data inside mtd7 (already erased past rootfs_blocks).
    if "mtd9" in found and found["mtd9"][1] == "rootfs_data":
        print("Erasing legacy mtd9 (rootfs_data / former osgi1, 50 MiB)...")
        res = ssh_cmd(args.host, "mtd erase rootfs_data && sync")
        print(res.stderr.decode(errors="replace").strip())
    else:
        print("Skipping osgi1 (read-only); tail of mtd7 is erased for auto-split rootfs_data.")

    # 6. Switch active boot slot in 'others' (preserving USERNAME/USERPASSWD)
    print("Switching active boot slot to Slot 0 (OpenWrt)...")
    res = ssh_cmd(args.host, "rm -f /tmp/factory.bin && IPKG_INSTROOT= /sbin/f673-fwslot switch 0")
    print(res.stdout.decode().strip())
    print("FLASH COMPLETE — ready to reboot and monitor UART!")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
