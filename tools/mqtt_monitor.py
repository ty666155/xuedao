#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Live MQTT monitor for the STM32F407 dashboard (STM32F407 + ESP8266).

Standard library only - no pip install needed.

Typical use
-----------
  python tools/mqtt_monitor.py
  python tools/mqtt_monitor.py --host 192.168.1.10 --prefix dash/01
  python tools/mqtt_monitor.py --cmd manual          # send a command, keep watching
  python tools/mqtt_monitor.py --csv run1.csv --timeout 60
  python tools/mqtt_monitor.py --once                 # one message then exit

What it shows
-------------
  data    dash/01/data    {"spd":..,"rpm":..,"tmp":..,"mode":..}
  status  dash/01/status  board health (uptime, heap, CAN counters, ...)
  ota     dash/01/ota/status / dash/01/res/status  raw text

If nothing arrives for --offline seconds the tool prints OFFLINE (the board
is off, the WiFi dropped, or the broker/topic prefix is wrong).
"""

import argparse
import json
import os
import random
import socket
import struct
import sys
import time

# ---------------------------------------------------------------------------
# Minimal MQTT 3.1.1 client (QoS 0) - same dialect the board speaks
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


class Mqtt(object):
    def __init__(self, host, port, client_id, keepalive=60):
        self.host, self.port = host, port
        self.client_id = client_id
        self.keepalive = keepalive
        self.sock = None
        self.buf = b""
        self.last_ping = time.time()

    def connect(self, timeout=8.0):
        self.sock = socket.create_connection((self.host, self.port), timeout=timeout)
        self.sock.settimeout(0.2)
        body = (mqtt_str("MQTT") + bytes([4, 0x02]) +
                struct.pack("!H", self.keepalive) + mqtt_str(self.client_id))
        self.sock.sendall(bytes([0x10]) + mqtt_remaining(len(body)) + body)
        deadline = time.time() + timeout
        while time.time() < deadline:
            p = self.read_packet(0.5)
            if p and p[0] == 0x20:
                if len(p[2]) >= 2 and p[2][1] != 0:
                    raise RuntimeError("CONNACK refused, code %d" % p[2][1])
                return
        raise TimeoutError("CONNACK timeout")

    def _recv(self):
        try:
            chunk = self.sock.recv(4096)
        except socket.timeout:
            return False
        if not chunk:
            raise ConnectionError("broker closed the connection")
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

    def subscribe(self, topic, pid=1):
        body = struct.pack("!H", pid) + mqtt_str(topic) + bytes([0])
        self.sock.sendall(bytes([0x82]) + mqtt_remaining(len(body)) + body)

    def publish(self, topic, payload):
        if isinstance(payload, str):
            payload = payload.encode("utf-8")
        body = mqtt_str(topic) + payload
        self.sock.sendall(bytes([0x30]) + mqtt_remaining(len(body)) + body)

    def ping_if_due(self):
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
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None


# ---------------------------------------------------------------------------
# Formatting helpers
# ---------------------------------------------------------------------------
def now_s():
    t = time.time()
    return time.strftime("%H:%M:%S", time.localtime(t)) + (".%03d" % int((t % 1) * 1000))


def hms(sec):
    try:
        sec = int(sec)
    except (TypeError, ValueError):
        return str(sec)
    d, sec = divmod(sec, 86400)
    h, sec = divmod(sec, 3600)
    m, s = divmod(sec, 60)
    if d:
        return "%dd%02d:%02d:%02d" % (d, h, m, s)
    if h:
        return "%d:%02d:%02d" % (h, m, s)
    return "%d:%02d" % (m, s)


ENUM_TEXT = {
    "esp": {0: "OFF", 1: "AT", 2: "WIFI", 3: "TCP", 4: "ERR"},
    "cl": {0: "OFF", 1: "CONN", 2: "ONLN", 3: "ERR"},
    "rst": {0: "-", 1: "POR", 2: "IWDG", 3: "WWDG", 4: "SW", 5: "BOR"},
    "mode": {0: "sim", 1: "manual"},
}


def fmt_status(obj):
    """One compact line for the board-health JSON."""
    order = [("up", "up", hms), ("heap", "heap", lambda v: str(v)),
             ("can200", "rx0x200", str), ("can201", "rx0x201", str),
             ("cerr", "canerr", str), ("esp", "esp", None),
             ("cl", "cloud", None), ("tx", "tx", str), ("err", "err", str),
             ("rst", "reset", None), ("mode", "mode", None), ("ver", "ver", str)]
    parts = []
    for key, label, fn in order:
        if key not in obj:
            continue
        val = obj[key]
        if fn is None:
            val = ENUM_TEXT.get(key, {}).get(val, val)
        else:
            try:
                val = fn(val)
            except (TypeError, ValueError):
                pass
        parts.append("%s=%s" % (label, val))
    known = set(k for k, _, _ in order)
    for key in obj:
        if key not in known:
            parts.append("%s=%s" % (key, obj[key]))
    return " ".join(parts)


def open_csv(path):
    try:
        new = not os.path.exists(path) or os.path.getsize(path) == 0
        f = open(path, "a", encoding="utf-8", newline="")
        if new:
            f.write("time,topic,payload\n")
        return f
    except OSError as e:
        print("[warn] cannot open csv %s: %s" % (path, e))
        return None


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Live MQTT monitor for the F407 dashboard (stdlib only).")
    ap.add_argument("--host", default="broker.emqx.io", help="broker host (default broker.emqx.io)")
    ap.add_argument("--port", type=int, default=1883, help="broker port (default 1883)")
    ap.add_argument("--prefix", default="dash/01", help="topic prefix (default dash/01)")
    ap.add_argument("--client-id", default=None, help="MQTT client id (must be unique)")
    ap.add_argument("--offline", type=float, default=5.0,
                    help="seconds without data before OFFLINE is printed (default 5)")
    ap.add_argument("--timeout", type=float, default=0.0,
                    help="stop after N seconds (default 0 = forever)")
    ap.add_argument("--once", action="store_true", help="exit after the first message")
    ap.add_argument("--raw", action="store_true", help="print every payload verbatim, no parsing")
    ap.add_argument("--quiet", action="store_true", help="only print data/status lines")
    ap.add_argument("--csv", default=None, help="append every message to this csv file")
    ap.add_argument("--cmd", action="append", default=None,
                    help="publish this text to <prefix>/cmd after connecting (repeatable)")
    ap.add_argument("--cmd-topic", default=None, help="override command topic (default <prefix>/cmd)")
    args = ap.parse_args(argv)

    data_topic = args.prefix + "/data"
    status_topic = args.prefix + "/status"
    cmd_topic = args.cmd_topic or (args.prefix + "/cmd")

    cid = args.client_id or ("dash_pc_%04d" % random.randint(0, 9999))
    mqtt = Mqtt(args.host, args.port, cid)

    if not args.quiet:
        print("broker : %s:%d" % (args.host, args.port))
        print("topic  : %s/#" % args.prefix)
        print("client : %s" % cid)
        print("-" * 78)

    try:
        mqtt.connect()
    except (OSError, RuntimeError, TimeoutError) as e:
        print("[error] cannot connect to %s:%d -> %s" % (args.host, args.port, e))
        return 2

    mqtt.subscribe(args.prefix + "/#")
    if not args.quiet:
        print("[ok] subscribed, waiting for messages...\n")

    if args.cmd:
        for c in args.cmd:
            mqtt.publish(cmd_topic, c)
            print("[tx] %s <- %s" % (cmd_topic, c))
        print("")

    csv = open_csv(args.csv) if args.csv else None
    t_start = time.time()
    last_data = None
    offline = False
    saw_any = False
    n_total = n_data = n_status = 0
    gaps = []
    prev_msg_t = None
    rc = 0

    try:
        while True:
            if args.timeout and (time.time() - t_start) >= args.timeout:
                break

            p = mqtt.read_packet(0.2)
            mqtt.ping_if_due()

            if p is None:
                # silence watchdog
                if last_data is not None and not offline:
                    age = time.time() - last_data
                    if age >= args.offline:
                        offline = True
                        print("[!!] OFFLINE - no data for %.1fs (board down / wifi lost / wrong topic?)"
                              % age)
                elif last_data is None and n_total == 0 and not offline and (time.time() - t_start) >= args.offline:
                    offline = True
                    print("[!!] no message at all since start - check SSID, broker host, topic prefix")
                continue

            ptype, topic, body = p
            if ptype != 0x30 or topic is None:
                continue

            n_total += 1
            now = time.time()
            if prev_msg_t is not None and topic == data_topic:
                gaps.append(now - prev_msg_t)
            prev_msg_t = now
            text = body.decode("utf-8", "replace")

            if csv:
                csv.write("%s,%s,%s\n" % (time.strftime("%Y-%m-%d %H:%M:%S"), topic,
                                          text.replace('"', "'")))
                csv.flush()

            if topic == data_topic:
                n_data += 1
                last_data = now
                if offline:
                    offline = False
                    if saw_any:
                        print("[ok] back online")
                if args.raw:
                    print("%s  %s" % (now_s(), text))
                else:
                    try:
                        o = json.loads(text)
                        print("%s  spd=%3s km/h  rpm=%5s  tmp=%4s C  mode=%s"
                              % (time.strftime("%H:%M:%S"), o.get("spd", "?"),
                                 o.get("rpm", "?"), o.get("tmp", "?"), o.get("mode", "?")))
                    except ValueError:
                        print("%s  [bad json] %s" % (time.strftime("%H:%M:%S"), text))

            elif topic == status_topic:
                n_status += 1
                if args.raw:
                    print("%s  %s" % (time.strftime("%H:%M:%S"), text))
                else:
                    try:
                        print("%s  [board] %s" % (time.strftime("%H:%M:%S"),
                                                  fmt_status(json.loads(text))))
                    except ValueError:
                        print("%s  [board] %s" % (time.strftime("%H:%M:%S"), text))

            elif not args.quiet:
                print("%s  [%s] %s" % (time.strftime("%H:%M:%S"), topic.split("/")[-1], text))

            if args.once and n_total:
                break
    except KeyboardInterrupt:
        print("")
    except (ConnectionError, OSError) as e:
        print("[error] connection lost: %s" % e)
        rc = 3
    finally:
        try:
            mqtt.close()
        except Exception:
            pass
        if csv:
            csv.close()

    dur = time.time() - t_start
    print("-" * 78)
    print("messages %d  (data %d, status %d)  over %.1fs" % (n_total, n_data, n_status, dur))
    if n_data and dur > 0:
        print("data rate %.1f msg/s (expect %.1f at 300ms period)"
              % (n_data / dur, 1.0 / 0.3))
    if gaps:
        gaps_sorted = sorted(gaps)
        print("gap max %.2fs  avg %.2fs" % (gaps_sorted[-1], sum(gaps) / len(gaps)))
    return rc


if __name__ == "__main__":
    sys.exit(main())
