#!/usr/bin/env python3
"""Capture the UART while sending a rename (POST /api/settings).

Usage: serial_rename_probe.py "NEW SERVICE NAME" [--port COM6] [--host 192.168.1.62]
"""
import argparse
import http.client
import sys
import threading
import time

import serial

lines = []
stop = False


def reader(s):
    buf = b""
    while not stop:
        try:
            d = s.read(4096)
        except Exception as e:
            lines.append("READERR %r" % (e,))
            break
        if not d:
            continue
        buf += d
        while b"\n" in buf:
            ln, buf = buf.split(b"\n", 1)
            txt = ln.decode("utf-8", "replace").rstrip("\r")
            lines.append(txt)


def main():
    global stop
    ap = argparse.ArgumentParser()
    ap.add_argument('service', help='new AirPrint service name')
    ap.add_argument('--port', default='COM6', help='serial port of the CH340 USB-UART')
    ap.add_argument('--host', default='l3151-print.local', help='ESP32 address')
    args = ap.parse_args()
    s = serial.Serial(args.port, 115200, timeout=0.2)
    t = threading.Thread(target=reader, args=(s,), daemon=True)
    t.start()
    time.sleep(0.5)

    body = "service=" + args.service.replace(" ", "%20") + "&host=l3151-print"
    print("POST body:", body)
    try:
        c = http.client.HTTPConnection(args.host, 80, timeout=8)
        c.request("POST", "/api/settings", body=body,
                  headers={"Content-Type": "application/x-www-form-urlencoded"})
        r = c.getresponse()
        print("HTTP", r.status, r.read().decode("utf-8", "replace"))
        c.close()
    except Exception as e:
        print("HTTP error:", e)

    time.sleep(12)
    stop = True
    time.sleep(0.3)
    s.close()
    print("----- UART tail -----")
    for ln in lines[-100:]:
        print(ln)


if __name__ == "__main__":
    main()
