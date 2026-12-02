#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
OTA host tool for the STM32F407 dashboard and STM32F103 CAN nodes.

Subcommands
-----------
  pack    Convert Intel HEX to raw BIN and print size / CRC32.
  mqtt    Publish an F407 image over MQTT (dash/01/ota).
  serial  Rescue-flash an F407 image through USART1 (bootloader protocol).
  can     Update an F103 node through PCAN-Basic (CAN 500 kbps).

Only the Python standard library is required.  The CAN subcommand loads
PCANBasic.dll through ctypes; the serial subcommand uses Win32 serial APIs
through ctypes, so no pyserial is needed.
"""

import argparse
import ctypes
import os
import random
import socket
import struct
import sys
import time
import zlib

# ---------------------------------------------------------------------------
# Intel HEX / binary helpers
# ---------------------------------------------------------------------------
def hex_to_bin(path):
    data = {}
    upper = 0
    with open(path, "r", encoding="ascii", errors="ignore") as f:
        for line in f:
            line = line.strip()
            if not line or line[0] != ":":
                continue
            raw = bytes.fromhex(line[1:])
            if len(raw) < 5:
                continue
            count, addr, rtype = raw[0], (raw[1] << 8) | raw[2], raw[3]
            payload = raw[4:4 + count]
            if (sum(raw) & 0xFF) != 0:
                raise ValueError("bad checksum: " + line)
            if rtype == 0x00:
                for i, b in enumerate(payload):
                    data[upper + addr + i] = b
            elif rtype == 0x01:
                break
            elif rtype == 0x02:
                upper = ((payload[0] << 8) | payload[1]) << 4
            elif rtype == 0x04:
                upper = ((payload[0] << 8) | payload[1]) << 16
    if not data:
        raise ValueError("no data records in " + path)
    lo, hi = min(data), max(data)
    out = bytearray([0xFF]) * (hi - lo + 1)
    for a, b in data.items():
        out[a - lo] = b
    return lo, bytes(out)


def load_image(path):
    ext = os.path.splitext(path)[1].lower()
    if ext in (".hex", ".ihx"):
        base, data = hex_to_bin(path)
        return base, data
    with open(path, "rb") as f:
        return None, f.read()


def crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF


def cmd_pack(args):
    base, data = load_image(args.file)
    out = args.output or (os.path.splitext(args.file)[0] + ".bin")
    if args.output:
        with open(out, "wb") as f:
            f.write(data)
    print("file   :", args.file)
    if base is not None:
        print("base   : 0x%08X" % base)
    print("size   : %d (0x%X)" % (len(data), len(data)))
    print("crc32  : 0x%08X (%d)" % (crc32(data), crc32(data)))
    if args.output:
        print("bin    :", out)
    if len(data) > 448 * 1024:
        print("WARNING: image is larger than the F407 Slot A (448 KB)")


# ---------------------------------------------------------------------------
# Minimal MQTT 3.1.1 client (QoS 0 only)
# ---------------------------------------------------------------------------
def mqtt_remaining(n):
    out = bytearray()
    while True:
        b = n % 128
        n //= 128
        if n:
            b |= 0x80
        out.append(b)
        if not n:
            return bytes(out)


def mqtt_str(s):
    b = s.encode("utf-8")
    return struct.pack("!H", len(b)) + b


class MqttClient:
    def __init__(self, host, port, client_id, keepalive=60):
        self.host = host
        self.port = port
        self.client_id = client_id
        self.keepalive = keepalive
        self.sock = None
        self.buf = b""
        self.last_ping = time.time()

    def connect(self, timeout=8.0):
        self.sock = socket.create_connection((self.host, self.port), timeout=timeout)
        self.sock.settimeout(0.2)
        body = mqtt_str("MQTT") + bytes([4, 0x02]) + struct.pack("!H", self.keepalive) + mqtt_str(self.client_id)
        pkt = bytes([0x10]) + mqtt_remaining(len(body)) + body
        self.sock.sendall(pkt)
        deadline = time.time() + timeout
        while time.time() < deadline:
            p = self.read_packet(0.5)
            if p and p[0] == 0x20:
                if len(p[2]) >= 2 and p[2][1] != 0:
                    raise RuntimeError("MQTT CONNACK refused, code %d" % p[2][1])
                return
        raise TimeoutError("MQTT CONNACK timeout")

    def _recv(self):
        try:
            chunk = self.sock.recv(4096)
        except socket.timeout:
            return False
        if not chunk:
            raise ConnectionError("MQTT connection closed")
        self.buf += chunk
        return True

    def read_packet(self, timeout=0.5):
        deadline = time.time() + timeout
        while True:
            if len(self.buf) >= 2:
                mult, rem, i = 1, 0, 1
                ok = False
                while i < len(self.buf) and i <= 4:
                    b = self.buf[i]
                    rem += (b & 0x7F) * mult
                    mult *= 128
                    i += 1
                    if not (b & 0x80):
                        ok = True
                        break
                if ok and len(self.buf) >= i + rem:
                    ptype = self.buf[0] & 0xF0
                    body = self.buf[i:i + rem]
                    self.buf = self.buf[i + rem:]
                    topic = None
                    if ptype == 0x30 and len(body) >= 2:
                        tl = (body[0] << 8) | body[1]
                        topic = body[2:2 + tl].decode("utf-8", "replace")
                        body = body[2 + tl:]
                    return ptype, topic, body
            if time.time() >= deadline:
                return None
            self._recv()

    def publish(self, topic, payload):
        if isinstance(payload, str):
            payload = payload.encode("utf-8")
        body = mqtt_str(topic) + payload
        self.sock.sendall(bytes([0x30]) + mqtt_remaining(len(body)) + body)
        self._maybe_ping()

    def subscribe(self, topic, pid=1):
        body = struct.pack("!H", pid) + mqtt_str(topic) + bytes([0])
        self.sock.sendall(bytes([0x82]) + mqtt_remaining(len(body)) + body)
        self._maybe_ping()

    def _maybe_ping(self):
        if time.time() - self.last_ping > 20:
            self.last_ping = time.time()
            try:
                self.sock.sendall(b"\xC0\x00")
            except OSError:
                pass

    def close(self):
        if self.sock:
            try:
                self.sock.sendall(b"\xE0\x00")
            except OSError:
                pass
            self.sock.close()
            self.sock = None


def wait_status(mqtt, topic, prefix, timeout):
    deadline = time.time() + timeout
    while time.time() < deadline:
        p = mqtt.read_packet(0.5)
        if not p:
            continue
        ptype, t, body = p
        if ptype == 0x30 and t == topic:
            text = body.decode("utf-8", "replace")
            print("  <-", text)
            if text.startswith(prefix):
                return text
    return None


def wait_ack(mqtt, topic, timeout=25.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        p = mqtt.read_packet(0.5)
        if not p:
            continue
        ptype, t, body = p
        if ptype == 0x30 and t == topic:
            text = body.decode("utf-8", "replace")
            if text.startswith("ACK "):
                try:
                    return int(text.split()[1])
                except (IndexError, ValueError):
                    return -1
            if text.startswith("ERR"):
                raise RuntimeError(text)
    return None


def _parse_resume(ans):
    for part in ans.split():
        if part.startswith("resume="):
            try:
                return int(part.split("=", 1)[1])
            except ValueError:
                return 0
    return 0


def _drain_status(mqtt, args):
    """Non-blocking: surface (and fail on) status messages during a stream."""
    while True:
        p = mqtt.read_packet(0)
        if not p:
            return
        ptype, t, body = p
        if ptype != 0x30 or t != args.status_topic:
            continue
        text = body.decode("utf-8", "replace")
        print("  <-", text)
        if text.startswith("ERR"):
            raise RuntimeError(text)


def _mqtt_push(mqtt, args, data, off, total):
    """Send DATA from off to total, then END.  Raises on a broken session."""
    if args.stream:
        _push_stream(mqtt, args, data, off, total)
    else:
        _push_window(mqtt, args, data, off, total)

    mqtt.publish(args.topic, "END")
    ans = wait_status(mqtt, args.status_topic, "OK INSTALL", 40)
    if not ans:
        raise RuntimeError("no OK INSTALL from device")
    print("  <-", ans)


def _push_stream(mqtt, args, data, off, total):
    chunk = args.chunk
    n = 0
    while off < total:
        piece = data[off:off + chunk]
        mqtt.publish(args.topic, "DATA %d %s" % (off, piece.hex().upper()))
        _drain_status(mqtt, args)
        off += len(piece)
        n += 1
        if n % 32 == 0 or off == total:
            print("  progress %d/%d (%.1f%%)" % (off, total, 100.0 * off / total))
        if args.delay:
            time.sleep(args.delay)


def _push_window(mqtt, args, data, off, total):
    """Send 'window' packets, then wait for one ACK.  Cuts the AT traffic 8x."""
    chunk = args.chunk
    win = max(1, args.window) * chunk
    confirmed = off
    last_print = off
    stall = 0

    while confirmed < total:
        wend = min(confirmed + win, total)
        for o in range(confirmed, wend, chunk):
            mqtt.publish(args.topic, "DATA %d %s" % (o, data[o:o + chunk].hex().upper()))
            if args.delay:
                time.sleep(args.delay)

        got = None
        for retry in range(4):
            if retry:
                print("  resend %d..%d (try %d/4)" % (confirmed, wend, retry + 1))
                for o in range(confirmed, wend, chunk):
                    mqtt.publish(args.topic, "DATA %d %s" % (o, data[o:o + chunk].hex().upper()))
                    if args.delay:
                        time.sleep(args.delay)
            try:
                got = wait_ack(mqtt, args.status_topic, 30.0)
            except RuntimeError as e:
                msg = str(e)
                if "off=" in msg:
                    try:
                        got = int(msg.split("off=")[1].split()[0])
                    except (IndexError, ValueError):
                        got = confirmed
                    print("  device reports off=%d, resync" % got)
                    break
                if "HEX" in msg:
                    print("  NAK (%s), resend window" % e)
                    continue
                raise
            if got is not None:
                break
            print("  no ACK for %d, retry %d/4" % (wend, retry + 1))

        if got is None:
            raise RuntimeError("no ACK at offset %d" % wend)
        got = min(got, total)
        if got <= confirmed:
            stall += 1
            if stall >= 5:
                raise RuntimeError("device stuck at offset %d" % got)
        else:
            stall = 0
        confirmed = got
        if (confirmed - last_print) >= 8192 or confirmed >= total:
            print("  progress %d/%d (%.1f%%)" % (confirmed, total, 100.0 * confirmed / total))
            last_print = confirmed


def cmd_mqtt(args):
    _, data = load_image(args.file)
    c = crc32(data)
    total = len(data)
    print("image size=%d crc=0x%08X" % (total, c))

    start_cmd = "STREAM" if args.stream else "START"
    attempt = 0
    last_resume = -1
    stalled = 0

    while True:
        attempt += 1
        if attempt > 10:
            raise RuntimeError("giving up after %d sessions" % (attempt - 1))

        client_id = args.client_id or ("ota_pc_%08x" % random.getrandbits(32))
        mqtt = MqttClient(args.host, args.port, client_id)
        mqtt.connect()
        print("MQTT connected to %s:%d  [session %d]" % (args.host, args.port, attempt))

        mqtt.subscribe(args.status_topic)
        time.sleep(0.3)

        # Clear a stale session, then retry START (telemetry may race with
        # the first packet).  OTA_Abort() only clears the busy flag, the
        # 16 KB checkpoint in the metadata survives, so START hands back the
        # offset it already has and we continue from there.
        mqtt.publish(args.topic, "ABORT")
        time.sleep(0.2)

        ans = None
        for k in range(4):
            mqtt.publish(args.topic, "%s %d %d %d" % (start_cmd, total, c, args.version))
            ans = wait_status(mqtt, args.status_topic, "OK START", 40)
            if ans:
                break
            print("  START not acknowledged, retry %d/4" % (k + 1))
            mqtt.publish(args.topic, "ABORT")
            time.sleep(0.5)

        if not ans:
            mqtt.close()
            stalled += 1
            if stalled >= 3:
                raise RuntimeError("no OK START from device")
            continue

        resume = _parse_resume(ans)
        print("  device resume=%d size=%d" % (resume, total))

        if resume == last_resume:
            stalled += 1
        else:
            stalled = 0
        last_resume = resume
        if stalled >= 3:
            mqtt.close()
            raise RuntimeError("device stopped making progress at offset %d" % resume)

        try:
            _mqtt_push(mqtt, args, data, resume, total)
            mqtt.close()
            return
        except (RuntimeError, TimeoutError, OSError) as e:
            print("!! session %d failed: %s" % (attempt, e))
        finally:
            try:
                mqtt.close()
            except Exception:
                pass

# ---------------------------------------------------------------------------
# Win32 serial (ctypes) for the F407 USART1 rescue protocol
# ---------------------------------------------------------------------------
GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
OPEN_EXISTING = 3
PURGE_TXCLEAR = 0x0004
PURGE_RXCLEAR = 0x0008


class DCB(ctypes.Structure):
    _fields_ = [
        ("DCBlength", ctypes.c_ulong),
        ("BaudRate", ctypes.c_ulong),
        ("Flags", ctypes.c_ulong),
        ("wReserved", ctypes.c_ushort),
        ("XonLim", ctypes.c_ushort),
        ("XoffLim", ctypes.c_ushort),
        ("ByteSize", ctypes.c_ubyte),
        ("Parity", ctypes.c_ubyte),
        ("StopBits", ctypes.c_ubyte),
        ("XonChar", ctypes.c_char),
        ("XoffChar", ctypes.c_char),
        ("ErrorChar", ctypes.c_char),
        ("EofChar", ctypes.c_char),
        ("EvtChar", ctypes.c_char),
        ("wReserved1", ctypes.c_ushort),
    ]


class COMMTIMEOUTS(ctypes.Structure):
    _fields_ = [
        ("ReadIntervalTimeout", ctypes.c_ulong),
        ("ReadTotalTimeoutMultiplier", ctypes.c_ulong),
        ("ReadTotalTimeoutConstant", ctypes.c_ulong),
        ("WriteTotalTimeoutMultiplier", ctypes.c_ulong),
        ("WriteTotalTimeoutConstant", ctypes.c_ulong),
    ]


class SerialPort:
    def __init__(self, port, baud=115200):
        k32 = ctypes.windll.kernel32
        self.k32 = k32
        k32.CreateFileW.restype = ctypes.c_void_p
        k32.CreateFileW.argtypes = [ctypes.c_wchar_p, ctypes.c_ulong, ctypes.c_ulong,
                                    ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong,
                                    ctypes.c_void_p]
        k32.ReadFile.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_ulong,
                                 ctypes.POINTER(ctypes.c_ulong), ctypes.c_void_p]
        k32.WriteFile.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_ulong,
                                  ctypes.POINTER(ctypes.c_ulong), ctypes.c_void_p]
        k32.BuildCommDCBW.argtypes = [ctypes.c_char_p, ctypes.c_void_p]
        k32.SetCommState.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        k32.SetCommTimeouts.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
        k32.PurgeComm.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
        k32.CloseHandle.argtypes = [ctypes.c_void_p]
        self.h = k32.CreateFileW("\\\\.\\" + port,
                                 GENERIC_READ | GENERIC_WRITE, 0, None,
                                 OPEN_EXISTING, 0, None)
        if not self.h or self.h == 2 ** 64 - 1:
            raise OSError("cannot open " + port)
        k32.SetupComm(self.h, 4096, 4096)
        dcb = DCB()
        dcb.DCBlength = ctypes.sizeof(DCB)
        if not k32.BuildCommDCBW(("baud=%d parity=N data=8 stop=1" % baud).encode("ascii"),
                                 ctypes.byref(dcb)):
            raise OSError("BuildCommDCB failed")
        if not k32.SetCommState(self.h, ctypes.byref(dcb)):
            raise OSError("SetCommState failed")
        to = COMMTIMEOUTS(50, 0, 100, 0, 2000)
        k32.SetCommTimeouts(self.h, ctypes.byref(to))
        k32.PurgeComm(self.h, PURGE_TXCLEAR | PURGE_RXCLEAR)

    def write(self, data):
        n = ctypes.c_ulong(0)
        buf = ctypes.create_string_buffer(data)
        if not self.k32.WriteFile(self.h, buf, len(data), ctypes.byref(n), None):
            raise OSError("WriteFile failed")
        return n.value

    def read(self, maxn=4096):
        buf = ctypes.create_string_buffer(maxn)
        n = ctypes.c_ulong(0)
        if not self.k32.ReadFile(self.h, buf, maxn, ctypes.byref(n), None):
            return b""
        return buf.raw[:n.value]

    def read_until(self, token, timeout=20.0):
        data = b""
        deadline = time.time() + timeout
        while time.time() < deadline:
            chunk = self.read()
            if chunk:
                data += chunk
                if token in data:
                    return data
            else:
                time.sleep(0.5)
        raise TimeoutError("timeout waiting for %r, got %r" % (token, data[-120:]))

    def close(self):
        self.k32.CloseHandle(self.h)


def cmd_serial(args):
    _, data = load_image(args.file)
    c = crc32(data)
    print("image size=%d crc=0x%08X" % (len(data), c))

    sp = SerialPort(args.port, args.baud)
    try:
        # Bootloader only listens for 'R' in the first 1.5 s after reset.
        # Send it repeatedly for 5 s so the user can press reset at any time.
        print("请现在按一下板子的复位键（60 秒内都有效）...")
        for _ in range(300):
            sp.write(b"R\r\n")
            time.sleep(0.2)
        sp.write(("START %d %d %d\r\n" % (len(data), c, args.version)).encode("ascii"))
        print("waiting for bootloader to erase Slot B ...")
        sp.read_until(b"OK\r\n", 30)

        sent = 0
        block = 1024
        while sent < len(data):
            piece = data[sent:sent + block]
            sp.write(piece)
            sp.read_until(b"K", 10)
            sent += len(piece)
            print("  %d/%d (%.1f%%)" % (sent, len(data), 100.0 * sent / len(data)))
        sp.read_until(b"DONE\r\n", 20)
        print("serial OTA done; board is rebooting and installing")
    finally:
        sp.close()


# ---------------------------------------------------------------------------
# PCAN-Basic (ctypes) for the F103 CAN bootloader
# ---------------------------------------------------------------------------
PCAN_USBBUS1 = 0x51
PCAN_BAUD_500K = 0x001C
PCAN_ERROR_OK = 0x00000
PCAN_ERROR_QRCVEMPTY = 0x00020


class TPCANMsg(ctypes.Structure):
    _fields_ = [
        ("ID", ctypes.c_ulong),
        ("MSGTYPE", ctypes.c_ubyte),
        ("LEN", ctypes.c_ubyte),
        ("DATA", ctypes.c_ubyte * 8),
    ]


class TPCANTimestamp(ctypes.Structure):
    _fields_ = [
        ("millis", ctypes.c_ulong),
        ("millis_overflow", ctypes.c_ushort),
        ("micros", ctypes.c_ushort),
    ]


class Pcan:
    def __init__(self, dll=None):
        if dll is None:
            dll = os.environ.get("PCANBASIC_DLL")
        candidates = [dll] if dll else []
        candidates += [
            r"D:\pcan\PCAN\PCAN-Basic-Windows\x64\PCANBasic.dll",
            r"C:\Program Files\PCAN\PCAN-Basic\PCANBasic.dll",
            "PCANBasic.dll",
        ]
        last = None
        for p in candidates:
            if not p:
                continue
            try:
                self.dll = ctypes.WinDLL(p)
                return
            except OSError as e:
                last = e
        raise OSError("PCANBasic.dll not found: %s" % last)

    def init(self, channel=PCAN_USBBUS1, baud=PCAN_BAUD_500K):
        self.channel = channel
        r = self.dll.CAN_Initialize(channel, baud, 0, 0, 0)
        if r != PCAN_ERROR_OK:
            raise RuntimeError("CAN_Initialize failed: 0x%X" % r)

    def uninit(self, channel=PCAN_USBBUS1):
        self.dll.CAN_Uninitialize(channel)

    def send(self, can_id, data):
        msg = TPCANMsg()
        msg.ID = can_id
        msg.MSGTYPE = 0
        msg.LEN = len(data)
        for i, b in enumerate(data):
            msg.DATA[i] = b
        r = self.dll.CAN_Write(self.channel, ctypes.byref(msg))
        if r != PCAN_ERROR_OK:
            raise RuntimeError("CAN_Write failed: 0x%X" % r)

    def recv(self, timeout=0.05):
        msg = TPCANMsg()
        ts = TPCANTimestamp()
        deadline = time.time() + timeout
        while time.time() < deadline:
            r = self.dll.CAN_Read(self.channel, ctypes.byref(msg), ctypes.byref(ts))
            if r == PCAN_ERROR_OK:
                return msg.ID, bytes(msg.DATA[:msg.LEN])
            if r != PCAN_ERROR_QRCVEMPTY:
                raise RuntimeError("CAN_Read failed: 0x%X" % r)
            time.sleep(0.001)
        return None

    def xfer(self, data, op, timeout=0.2):
        self.send(0x7A0, data)
        msg = self.recv(timeout)
        if msg and msg[0] == 0x7A1 and len(msg[1]) >= 8 and msg[1][1] == op:
            return msg[1]
        return None


def cmd_can(args):
    _, data = load_image(args.file)
    c = crc32(data)
    if len(data) > 24 * 1024:
        raise ValueError("F103 image must fit 24 KB")
    print("image size=%d crc=0x%08X role=%d" % (len(data), c, args.role))

    pcan = Pcan(args.dll)
    pcan.init(args.channel, PCAN_BAUD_500K)
    try:
        # Ask the running app to reset into the bootloader.
        pcan.send(0x7A0, bytes([0x10, args.role, ord("O"), ord("T"), ord("A"), ord("!"), 0, 0]))
        time.sleep(0.4)

        info = bytes([0x12,
                      ((args.role & 0x03) << 6) | (args.version & 0x3F),
                      c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, (c >> 24) & 0xFF,
                      len(data) & 0xFF, (len(data) >> 8) & 0xFF])
        rsp = None
        for _ in range(10):
            rsp = pcan.xfer(info, 0x12, 0.3)
            if rsp:
                break
        if not rsp or rsp[0] != 0:
            raise RuntimeError("INFO not acknowledged: %r" % (rsp,))
        print("INFO acknowledged, bootloader role=%d" % rsp[6])

        seq = 0
        off = 0
        while off < len(data):
            piece = data[off:off + 6]
            if len(piece) < 6:
                piece = piece + b"\xFF" * (6 - len(piece))
            frame = bytes([0x13, seq & 0xFF]) + piece

            ok = False
            for retry in range(5):
                rsp = pcan.xfer(frame, 0x13, 0.2)
                if rsp and rsp[0] == 0:
                    ok = True
                    break
                time.sleep(0.5)
            if not ok:
                raise RuntimeError("DATA seq %d not acknowledged: %r" % (seq, rsp))

            seq = (seq + 1) & 0xFF
            off += min(6, len(data) - off)
            if seq % 64 == 0:
                print("  %d/%d (%.1f%%)" % (off, len(data), 100.0 * off / len(data)))

        rsp = None
        for _ in range(5):
            rsp = pcan.xfer(bytes([0x14, args.role, 0, 0, 0, 0, 0, 0]), 0x14, 0.5)
            if rsp:
                break
        if not rsp or rsp[0] != 0:
            raise RuntimeError("END not acknowledged: %r" % (rsp,))
        print("CAN OTA accepted; node will reboot and install")
    finally:
        pcan.uninit(args.channel)


RES_TOPIC = "dash/01/res"
RES_STATUS = "dash/01/res/status"


def mk_res_package(pairs):
    """'RPK1' | count u16 | 0 u16 | (key[16] | len u16 | value)..."""
    body = bytearray(b"RPK1")
    body += struct.pack("<HH", len(pairs), 0)
    for k, v in pairs:
        kb = k.encode("ascii")[:16].ljust(16, b"\x00")
        vb = v.encode("ascii")[:32]
        body += kb + struct.pack("<H", len(vb)) + vb
    return bytes(body)


def cmd_mkres(args):
    pairs = []
    for item in args.kv:
        if "=" not in item:
            raise SystemExit("bad kv: %s" % item)
        k, v = item.split("=", 1)
        pairs.append((k, v))
    data = mk_res_package(pairs)
    with open(args.out, "wb") as f:
        f.write(data)
    print("package: %s  size=%d  entries=%d  crc=0x%08X" % (args.out, len(data), len(pairs), crc32(data)))


def cmd_res(args):
    _, data = load_image(args.file)
    c = crc32(data)
    print("package size=%d crc=0x%08X" % (len(data), c))

    mqtt = MqttClient(args.host, args.port,
                      args.client_id or ("res_pc_%08x" % random.getrandbits(32)))
    mqtt.connect()
    print("MQTT connected to %s:%d" % (args.host, args.port))
    mqtt.subscribe(args.status_topic)
    time.sleep(0.3)

    mqtt.publish(args.topic, "RES_QUERY")
    wait_status(mqtt, args.status_topic, "RES ", 6)

    mqtt.publish(args.topic, "RES_START %d %d %d" % (len(data), c, args.version))
    ans = wait_status(mqtt, args.status_topic, "OK RES START", 20)
    if not ans:
        raise RuntimeError("no OK RES START from device")
    print("  <-", ans)

    off = 0
    while off < len(data):
        piece = data[off:off + args.chunk]
        expect = off + len(piece)
        ack = None
        for retry in range(4):
            mqtt.publish(args.topic, "RES_DATA %d %s" % (off, piece.hex().upper()))
            try:
                ack = wait_ack(mqtt, args.status_topic, 20.0)
            except RuntimeError as e:
                if "HEX" in str(e):
                    print("  NAK (%s), resend" % e)
                    continue
                raise
            if ack is not None:
                break
            print("  no ACK for %d, retry %d/4" % (off, retry + 1))
        if ack is None:
            raise RuntimeError("no ACK at offset %d" % off)
        off = expect
        print("  %d/%d (%.0f%%)" % (off, len(data), 100.0 * off / len(data)))

    mqtt.publish(args.topic, "RES_END")
    ans = wait_status(mqtt, args.status_topic, "OK RES INSTALL", 20)
    if not ans:
        raise RuntimeError("no OK RES INSTALL from device")
    print("  <-", ans)

    mqtt.publish(args.topic, "RES_QUERY")
    wait_status(mqtt, args.status_topic, "RES ", 6)
    mqtt.close()


# ---------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(description="OTA host tool (F407 MQTT/serial, F103 CAN)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("pack", help="convert HEX to BIN and print CRC")
    p.add_argument("file")
    p.add_argument("-o", "--output")
    p.set_defaults(func=cmd_pack)

    m = sub.add_parser("mqtt", help="F407 OTA over MQTT")
    m.add_argument("file")
    m.add_argument("--host", default="broker.emqx.io")
    m.add_argument("--port", type=int, default=1883)
    m.add_argument("--client-id")
    m.add_argument("--topic", default="dash/01/ota")
    m.add_argument("--status-topic", default="dash/01/ota/status")
    m.add_argument("--window", type=int, default=8, help="packets per ACK in ACK mode")
    m.add_argument("--chunk", type=int, default=128)
    m.add_argument("--stream", action="store_true", help="no per-packet ACK (recommended when ESP ACK is unstable)")
    m.add_argument("--delay", type=float, default=0.05)  # stream mode pacing
    m.add_argument("--version", type=int, default=1)
    m.set_defaults(func=cmd_mqtt)

    s = sub.add_parser("serial", help="F407 rescue flash over USART1")
    s.add_argument("file")
    s.add_argument("--port", required=True, help="COM3")
    s.add_argument("--baud", type=int, default=115200)
    s.add_argument("--version", type=int, default=1)
    s.set_defaults(func=cmd_serial)

    mk = sub.add_parser("mkres", help="build a resource package from key=value")
    mk.add_argument("out")
    mk.add_argument("kv", nargs="+")
    mk.set_defaults(func=cmd_mkres)

    rp = sub.add_parser("res", help="push a resource package (dash/01/res)")
    rp.add_argument("file")
    rp.add_argument("--host", default="broker.emqx.io")
    rp.add_argument("--port", type=int, default=1883)
    rp.add_argument("--client-id")
    rp.add_argument("--topic", default=RES_TOPIC)
    rp.add_argument("--status-topic", default=RES_STATUS)
    rp.add_argument("--chunk", type=int, default=128)
    rp.add_argument("--version", type=int, default=1)
    rp.set_defaults(func=cmd_res)

    c = sub.add_parser("can", help="F103 OTA over PCAN")
    c.add_argument("file")
    c.add_argument("--role", type=int, required=True, choices=(1, 2))
    c.add_argument("--channel", type=lambda x: int(x, 0), default=PCAN_USBBUS1)
    c.add_argument("--dll")
    c.add_argument("--version", type=int, default=1)
    c.set_defaults(func=cmd_can)

    args = ap.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
