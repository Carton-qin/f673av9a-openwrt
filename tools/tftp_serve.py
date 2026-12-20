#!/usr/bin/env python3
"""Minimal read-only TFTP server (RRQ only, RFC 1350) for U-Boot RAM boot."""
import os, socket, struct, sys

def serve(filepath, bind_ip='0.0.0.0', port=69):
    data = open(filepath, 'rb').read()
    fname = os.path.basename(filepath)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind((bind_ip, port))
    print(f'TFTP serving {fname} ({len(data)} bytes) on {bind_ip}:{port} (Ctrl+C to stop)', flush=True)
    while True:
        pkt, addr = sock.recvfrom(2048)
        if len(pkt) < 4:
            continue
        opcode = struct.unpack('!H', pkt[:2])[0]
        if opcode != 1:
            continue
        parts = pkt[2:].split(b'\x00')
        req_name = parts[0].decode('latin-1', errors='replace')
        print(f'RRQ {req_name!r} from {addr}', flush=True)
        # Serve the requested file regardless of minor name mismatch only if exact match
        if os.path.basename(req_name) != fname:
            err = struct.pack('!HH', 5, 1) + b'File not found\x00'
            sock.sendto(err, addr)
            continue
        tx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        tx.settimeout(3.0)
        blk = 1
        off = 0
        blksize = 512
        # Support optional tsize/blksize OACK if requested by U-Boot
        opts = {}
        i = 2
        while i + 1 < len(parts) and parts[i]:
            opts[parts[i].decode('latin-1').lower()] = parts[i+1].decode('latin-1')
            i += 2
        if opts:
            oack = struct.pack('!H', 6)
            if 'blksize' in opts:
                blksize = max(512, min(1468, int(opts['blksize'])))
                oack += b'blksize\x00' + str(blksize).encode() + b'\x00'
            if 'tsize' in opts:
                oack += b'tsize\x00' + str(len(data)).encode() + b'\x00'
            if len(oack) > 2:
                tx.sendto(oack, addr)
                try:
                    ack, _ = tx.recvfrom(512)
                except socket.timeout:
                    tx.close()
                    continue
        while True:
            chunk = data[off:off+blksize]
            frame = struct.pack('!HH', 3, blk & 0xffff) + chunk
            for retry in range(5):
                tx.sendto(frame, addr)
                try:
                    ack, _ = tx.recvfrom(512)
                    op, ablk = struct.unpack('!HH', ack[:4])
                    if op == 4 and ablk == (blk & 0xffff):
                        break
                except socket.timeout:
                    continue
            else:
                print(f'Timeout at block {blk}', flush=True)
                break
            off += len(chunk)
            blk += 1
            if off % (blksize * 256) == 0:
                print(f'  sent {off}/{len(data)} bytes ({100*off//len(data)}%)', flush=True)
            if len(chunk) < blksize:
                print(f'DONE: sent {off} bytes to {addr}', flush=True)
                break
        tx.close()

if __name__ == '__main__':
    if len(sys.argv) < 2:
        print(f'Usage: sudo python3 {sys.argv[0]} <file> [bind_ip] [port]')
        sys.exit(1)
    serve(sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else '0.0.0.0', int(sys.argv[3]) if len(sys.argv) > 3 else 69)
