#!/usr/bin/env python3
"""
Lossless outbound SSH backup of all 12 read-only SPI-NAND MTD partitions
(256 MiB total) from a RAM-booted F673AV9a OpenWrt initramfs image.
Runs outbound from macOS so macOS Firewall does not block incoming transfers.
"""
import hashlib, os, subprocess, sys

HOST = sys.argv[1] if len(sys.argv) > 1 else 'root@192.168.100.250'
OUT_DIR = sys.argv[2] if len(sys.argv) > 2 else os.path.abspath('backup_256m')
SSH_OPTS = ['-o', 'StrictHostKeyChecking=no', '-o', 'UserKnownHostsFile=/dev/null', '-o', 'ConnectTimeout=10']

def ssh_run(cmd: str) -> bytes:
    return subprocess.check_output(['ssh', *SSH_OPTS, HOST, cmd])

def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    proc_mtd = ssh_run('cat /proc/mtd').decode()
    print('=== /proc/mtd ===\n' + proc_mtd, flush=True)
    open(os.path.join(OUT_DIR, 'proc_mtd.txt'), 'w').write(proc_mtd)

    # Also capture key live hardware diagnostics before anything else
    diag_cmd = (
        'echo "=== uname ==="; uname -a; '
        'echo "=== cpuinfo ==="; cat /proc/cpuinfo; '
        'echo "=== meminfo ==="; head -n 5 /proc/meminfo; '
        'echo "=== cmdline ==="; cat /proc/cmdline; '
        'echo "=== lspci ==="; lspci -nnk 2>&1; '
        'echo "=== ip link ==="; ip -br link; '
        'echo "=== dmesg ==="; dmesg'
    )
    open(os.path.join(OUT_DIR, 'initramfs_diag.txt'), 'wb').write(ssh_run(diag_cmd))

    sums = []
    for line in proc_mtd.splitlines()[1:]:
        parts = line.split()
        if len(parts) < 4:
            continue
        dev = parts[0].rstrip(':')
        size = int(parts[1], 16)
        name = parts[3].strip('"')
        out_path = os.path.join(OUT_DIR, f'{dev}_{name}.bin')
        print(f'Dumping /dev/{dev} ({name}, {size // 1024 // 1024} MiB) -> {out_path} ...', flush=True)
        remote_sha = ssh_run(f'sha256sum /dev/{dev}').decode().split()[0]
        h = hashlib.sha256()
        with open(out_path, 'wb') as f:
            p = subprocess.Popen(['ssh', *SSH_OPTS, HOST, f'cat /dev/{dev}'], stdout=subprocess.PIPE)
            while True:
                chunk = p.stdout.read(262144)
                if not chunk:
                    break
                f.write(chunk)
                h.update(chunk)
            rc = p.wait()
            if rc != 0:
                raise RuntimeError(f'cat /dev/{dev} exited {rc}')
        local_sha = h.hexdigest()
        local_sz = os.path.getsize(out_path)
        if local_sz != size or local_sha != remote_sha:
            raise RuntimeError(f'MISMATCH on {dev} ({name}): sz {local_sz}!={size} sha {local_sha}!={remote_sha}')
        print(f'  OK {local_sz} bytes sha256={local_sha}', flush=True)
        sums.append(f'{local_sha}  {dev}_{name}.bin\n')

    with open(os.path.join(OUT_DIR, 'SHA256SUMS'), 'w') as f:
        f.writelines(sums)
    print(f'ALL {len(sums)} PARTITIONS BACKED UP AND VERIFIED IN {OUT_DIR}', flush=True)

if __name__ == '__main__':
    main()
