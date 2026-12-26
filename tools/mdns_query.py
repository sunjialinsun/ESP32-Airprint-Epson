#!/usr/bin/env python3
"""Minimal mDNS browser: list _ipp._tcp and _universal._sub._ipp._tcp PTR names."""
import socket
import struct
import sys
import time


def enc_name(name):
    out = b""
    for label in name.rstrip(".").split("."):
        out += bytes([len(label)]) + label.encode()
    return out + b"\x00"


def read_name(buf, off):
    labels = []
    jumped = False
    end = off
    for _ in range(64):
        if off >= len(buf):
            break
        l = buf[off]
        if l == 0:
            if not jumped:
                end = off + 1
            break
        if l & 0xC0 == 0xC0:
            ptr = struct.unpack_from(">H", buf, off)[0] & 0x3FFF
            if not jumped:
                end = off + 2
                jumped = True
            off = ptr
            continue
        labels.append(buf[off + 1:off + 1 + l].decode("utf-8", "replace"))
        off += 1 + l
    return ".".join(labels), end


def query(name, timeout=2.5):
    q = struct.pack(">HHHHHH", 0, 0, 1, 0, 0, 0) + enc_name(name) + struct.pack(">HH", 12, 1)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 2)
    s.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
    s.settimeout(0.3)
    s.sendto(q, ("224.0.0.251", 5353))
    names = {}
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            data, _ = s.recvfrom(9000)
        except socket.timeout:
            continue
        if len(data) < 12:
            continue
        _id, flags, qd, an, ns, ar = struct.unpack_from(">HHHHHH", data, 0)
        if flags & 0x8000 == 0:
            continue
        off = 12
        try:
            for _ in range(qd):
                _, off = read_name(data, off)
                off += 4
            for _ in range(an + ns + ar):
                rname, off = read_name(data, off)
                if off + 10 > len(data):
                    break
                rtype, rclass, ttl, rdlen = struct.unpack_from(">HHIH", data, off)
                off += 10
                rdata_off = off
                off += rdlen
                if rtype == 12:      # PTR
                    target, _ = read_name(data, rdata_off)
                    names.setdefault(rname, set()).add(target)
                elif rtype == 33:    # SRV
                    tgt, _ = read_name(data, rdata_off + 6)
                    names.setdefault("SRV " + rname, set()).add(tgt)
        except Exception:
            pass
    s.close()
    return names


def main():
    for n in ("_ipp._tcp.local", "_universal._sub._ipp._tcp.local"):
        print("== %s ==" % n)
        for k, v in query(n).items():
            for x in v:
                print("  ", k, "->", x)


if __name__ == "__main__":
    main()
