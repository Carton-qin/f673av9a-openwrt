#!/usr/bin/env python3
"""Minimal pure-Python YMODEM-1K sender for U-Boot `loady` over macOS serial."""
import fcntl, os, select, struct, sys, termios, time

SOH, STX, EOT, ACK, NAK, CAN, CRC = 0x01, 0x02, 0x04, 0x06, 0x15, 0x18, 0x43
IOSSIOSPEED = 0x80045402

def crc16_ccitt(data: bytes) -> int:
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if (crc & 0x8000) else (crc << 1) & 0xFFFF
    return crc

def open_serial(port: str, baud: int) -> int:
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    set_baud(fd, baud)
    return fd

def set_baud(fd: int, baud: int) -> None:
    a = termios.tcgetattr(fd)
    a[0] = a[1] = a[3] = 0
    a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    a[4] = a[5] = termios.B9600
    a[6][termios.VMIN] = 0
    a[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, a)
    fcntl.ioctl(fd, IOSSIOSPEED, struct.pack('I', baud))

def write_all(fd: int, data: bytes) -> None:
    view = memoryview(data)
    sent = 0
    while sent < len(data):
        try:
            n = os.write(fd, view[sent:])
            sent += n
        except BlockingIOError:
            select.select([], [fd], [], 0.2)

def read_byte(fd: int, timeout: float):
    end = time.time() + timeout
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], min(0.2, max(0.01, end - time.time())))
        if r:
            d = os.read(fd, 1)
            if d:
                return d[0]
    return None

def wait_for_c(fd: int, timeout: float = 15.0) -> bool:
    end = time.time() + timeout
    while time.time() < end:
        b = read_byte(fd, min(1.0, max(0.1, end - time.time())))
        if b == CRC:
            return True
    return False

def drain(fd: int, wait: float = 0.3) -> bytes:
    out = bytearray()
    end = time.time() + wait
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.05)
        if r:
            d = os.read(fd, 4096)
            if d:
                out.extend(d)
    return bytes(out)

def send_packet(fd: int, seq: int, payload: bytes, use_1k: bool = True, retries: int = 10) -> None:
    size = 1024 if use_1k else 128
    hdr_b = STX if use_1k else SOH
    if len(payload) < size:
        payload = payload + (b'\x1a' if seq > 0 else b'\x00') * (size - len(payload))
    crc = crc16_ccitt(payload)
    frame = bytes([hdr_b, seq & 0xFF, (~seq) & 0xFF]) + payload + struct.pack('>H', crc)
    for attempt in range(retries):
        write_all(fd, frame)
        end = time.time() + 5.0
        while time.time() < end:
            resp = read_byte(fd, min(1.0, max(0.05, end - time.time())))
            if resp == ACK:
                return
            if resp == NAK:
                break
            if resp == CAN:
                raise RuntimeError(f'Receiver cancelled at seq {seq}')
            # Ignore stray bytes (e.g., extra 'C' or echoed banner) and keep waiting
        if attempt == retries - 1:
            raise RuntimeError(f'Failed at seq {seq}, retries exhausted')

def ymodem_send(port: str, addr: str, filepath: str, ctrl_baud: int = 115200, xfer_baud: int = 115200) -> str:
    data = open(filepath, 'rb').read()
    fname = os.path.basename(filepath)
    fd = open_serial(port, ctrl_baud)
    try:
        drain(fd, 0.2)
        write_all(fd, b'\r')
        drain(fd, 0.4)
        if xfer_baud != ctrl_baud:
            cmd = f'loady {addr} {xfer_baud}\r'.encode()
            write_all(fd, cmd)
            # Wait for "## Switch baudrate to ... and press ENTER ..."
            time.sleep(0.8)
            drain(fd, 0.3)
            set_baud(fd, xfer_baud)
            time.sleep(0.2)
            write_all(fd, b'\r')
            # Wait for the Ready banner first so we don't match stray bytes
            buf = bytearray()
            deadline = time.time() + 10.0
            while time.time() < deadline and b'Ready for binary' not in buf:
                r, _, _ = select.select([fd], [], [], 0.2)
                if r:
                    d = os.read(fd, 4096)
                    if d:
                        buf.extend(d)
            if b'Ready for binary' not in buf:
                raise RuntimeError(f'Missing Ready banner at {xfer_baud}: {buf!r}')
        else:
            write_all(fd, f'loady {addr}\r'.encode())
        if not wait_for_c(fd, 15.0):
            raise RuntimeError('Timed out waiting for YMODEM C handshake')
        # Header block (seq 0, 128B)
        hdr = fname.encode('ascii') + b'\x00' + f'{len(data)}'.encode('ascii') + b'\x00'
        send_packet(fd, 0, hdr, use_1k=False)
        if not wait_for_c(fd, 10.0):
            # Some U-Boot builds send C immediately or wait slightly
            pass
        t0 = time.time()
        seq = 1
        off = 0
        total = len(data)
        last_pct = -1
        while off < total:
            rem = total - off
            use_1k = rem > 128
            chunk = data[off:off + (1024 if use_1k else 128)]
            send_packet(fd, seq, chunk, use_1k=use_1k)
            off += len(chunk)
            seq += 1
            pct = (off * 100) // total
            if pct >= last_pct + 10 or off == total:
                last_pct = pct
                rate = off / max(0.001, time.time() - t0)
                print(f'  {off}/{total} bytes ({pct}%) @ {rate/1024:.1f} KiB/s', flush=True)
        # EOT handshake
        for _ in range(5):
            write_all(fd, bytes([EOT]))
            r = read_byte(fd, 3.0)
            if r == ACK:
                break
        # Wait for C then send empty header block to finish batch
        wait_for_c(fd, 3.0)
        send_packet(fd, 0, b'\x00' * 128, use_1k=False)
        time.sleep(0.5)
        tail = drain(fd, 1.5)
        if xfer_baud != ctrl_baud:
            # U-Boot restores 115200 after printing "## Switch baudrate to 115200 bps and press ESC ..."
            set_baud(fd, ctrl_baud)
            time.sleep(0.3)
            write_all(fd, b'\x1b\r')
            tail += drain(fd, 1.2)
        return tail.decode('latin-1', errors='replace')
    finally:
        os.close(fd)

if __name__ == '__main__':
    if len(sys.argv) < 4:
        print(f'Usage: {sys.argv[0]} <port> <load_addr> <file> [xfer_baud]')
        sys.exit(1)
    xb = int(sys.argv[4]) if len(sys.argv) > 4 else 115200
    print(ymodem_send(sys.argv[1], sys.argv[2], sys.argv[3], 115200, xb))
