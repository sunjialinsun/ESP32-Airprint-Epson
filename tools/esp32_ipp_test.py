#!/usr/bin/env python3
"""Submit a URF (image/urf) test page to the ESP32 AirPrint server via IPP Print-Job.

Full chain test without an iPhone: IPP -> URF decode -> epson-l3150 driver -> USB -> L3151.
The page artwork reuses epson_escpr_test.make_row (the pattern validated on the L3151).
Tests the RLE/literal URF encodings the firmware's raster.c accepts.
"""
import argparse
import http.client
import json
import struct
import sys
import time

import epson_escpr_test as tp

A4_W, A4_H, DPI = 2977, 4210, 360          # paper px at 360 dpi (driver's ceil geometry)
X0, Y0 = 42, 42                             # 3 mm margins
PW, PH = 2893, 3970                         # printable px (matches the driver)


def enc_chunks(row, width):
    out = bytearray()
    x = 0
    while x < width:
        px = row[x * 3:x * 3 + 3]
        run = 1
        lim = min(128, width - x)
        while run < lim and row[(x + run) * 3:(x + run) * 3 + 3] == px:
            run += 1
        if run >= 2:
            out.append(run - 1)
            out += px
            x += run
        else:
            start = x
            x += 1
            while x < width and x - start < 128:
                p2 = row[x * 3:x * 3 + 3]
                r3 = 1
                while r3 < 3 and x + r3 < width and row[(x + r3) * 3:(x + r3) * 3 + 3] == p2:
                    r3 += 1
                if r3 >= 3:
                    break
                x += 1
            cnt = x - start
            if cnt == 1:
                out.append(0)
                out += row[start * 3:start * 3 + 3]
            else:
                out.append(257 - cnt)
                out += row[start * 3:x * 3]
    return bytes(out)


def build_urf():
    white = b'\xff' * (A4_W * 3)
    lines = []
    for y in range(A4_H):
        if Y0 <= y < Y0 + PH:
            row = b'\xff' * (X0 * 3) + tp.make_row(y - Y0, PW, PH) + b'\xff' * ((A4_W - X0 - PW) * 3)
        else:
            row = white
        lines.append(b'\x80' if row == white else enc_chunks(row, A4_W))

    # collapse identical consecutive lines with the URF repeat byte
    raster = bytearray()
    i = 0
    while i < len(lines):
        j = i + 1
        while j < len(lines) and lines[j] == lines[i] and j - i < 256:
            j += 1
        raster.append(j - i - 1)
        raster += lines[i]
        i = j

    ph = bytearray(32)
    ph[0] = 24          # bits per pixel (RGB)
    ph[1] = 19          # sRGB
    ph[2] = 0           # duplex
    ph[3] = 1           # quality
    struct.pack_into('>III', ph, 12, A4_W, A4_H, DPI)
    return b'UNIRAST\x00' + struct.pack('>I', 1) + bytes(ph) + bytes(raster)


def ipp_attr(tag, name, value):
    if isinstance(value, str):
        value = value.encode()
    return bytes([tag]) + struct.pack('>H', len(name)) + name.encode() + struct.pack('>H', len(value)) + value


def build_ipp(host, urf):
    b = bytearray()
    b += b'\x01\x01'                    # IPP/1.1
    b += struct.pack('>H', 0x0002)      # Print-Job
    b += struct.pack('>I', 1)           # request-id
    b += b'\x01'                        # operation-attributes-tag
    b += ipp_attr(0x47, 'attributes-charset', 'utf-8')
    b += ipp_attr(0x48, 'attributes-natural-language', 'en')
    b += ipp_attr(0x45, 'printer-uri', f'ipp://{host}:631/ipp/print')
    b += ipp_attr(0x42, 'requesting-user-name', 'pctest')
    b += ipp_attr(0x42, 'job-name', 'PC URF test')
    b += ipp_attr(0x49, 'document-format', 'image/urf')
    b += b'\x03'                        # end-of-attributes
    b += urf
    return bytes(b)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--host', default='l3151-print.local',
                    help='ESP32 address or mDNS host name (e.g. 192.168.1.62)')
    ap.add_argument('--dry', action='store_true', help='only build the URF file')
    args = ap.parse_args()

    urf = build_urf()
    with open('urf_test.urf', 'wb') as f:
        f.write(urf)
    print('URF bytes:', len(urf))
    if args.dry:
        return

    body = build_ipp(args.host, urf)
    print('IPP body bytes:', len(body))
    t0 = time.time()
    conn = http.client.HTTPConnection(args.host, 631, timeout=420)
    conn.request('POST', '/ipp/print', body=body,
                 headers={'Content-Type': 'application/ipp', 'Content-Length': str(len(body))})
    r = conn.getresponse()
    resp = r.read()
    print('HTTP', r.status, 'in %.1fs' % (time.time() - t0), 'resp bytes', len(resp))
    if len(resp) >= 8:
        print('IPP version %d.%d status 0x%04x request-id %d' % (
            resp[0], resp[1], struct.unpack_from('>H', resp, 2)[0], struct.unpack_from('>I', resp, 4)[0]))
    # print a readable tail of any message attributes
    for name in (b'status-message', b'job-id', b'job-state', b'job-state-reasons'):
        i = resp.find(name)
        if i >= 0:
            ln = struct.unpack_from('>H', resp, i + len(name))[0]
            val = resp[i + len(name) + 2:i + len(name) + 2 + ln]
            print(' ', name.decode(), '=', val)
    conn.close()

    # poll device state until the printer is idle again
    for _ in range(60):
        time.sleep(2)
        try:
            c = http.client.HTTPConnection(args.host, 80, timeout=5)
            c.request('GET', '/api/status')
            d = json.loads(c.getresponse().read())
            c.close()
        except Exception as e:
            print('state poll failed:', e)
            continue
        p = d['printer']
        j = p.get('job') or {}
        print('state:', p.get('state'), '| busy:', p.get('busy'), '| job:',
              j.get('name'), j.get('state'))
        if not p.get('busy'):
            break


if __name__ == '__main__':
    sys.exit(main())
