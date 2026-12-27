#!/usr/bin/env python3
"""Epson L3151 ESC/P-R USB test page via Windows RAW print queue.

Port of the ESC/P-R job encoder from hmDsh (EscPrEncoder.ets, verified on L805),
whose command layout comes from epson-inkjet-printer-escpr (GPL) lib/epson-escpr-api.c.

EscPr cmd frame : ESC + cls(1) + param_len(u32 LE) + name(4 ASCII) + params
REMOTE1 cmd     : name(2 ASCII) + len(u16 LE, incl. the 0x00) + 0x00 + params
Geometry params (setj) and raster offsets (dsnd) are BIG endian.
Raster row      : RGB888, optional RLE (control 0x00..0x7f => n+1 literal px,
                  0x80..0xff => 1 px repeated 257-n times).
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import math
import os
import struct
import sys
import time

ESC = 0x1B


def u16be(v):
    return struct.pack('>H', v & 0xFFFF)


def u32be(v):
    return struct.pack('>I', v & 0xFFFFFFFF)


def u16le(v):
    return struct.pack('<H', v & 0xFFFF)


def u32le(v):
    return struct.pack('<I', v & 0xFFFFFFFF)


def px_floor(mm, dpi):
    return int(mm / 25.4 * dpi)


def px_ceil(mm, dpi):
    return int(math.ceil(mm / 25.4 * dpi))


class Writer:
    def __init__(self):
        self.b = bytearray()

    def cmd_header(self, cls, name, param_len):
        self.b += bytes([ESC]) + cls.encode('ascii') + u32le(param_len) + name.encode('ascii')

    def remote_cmd(self, name, params):
        params = bytes(params)
        self.b += name.encode('ascii') + u16le(len(params) + 1) + b'\x00' + params


# ---------------------------------------------------------------------------
# RLE (pixel-based), same algorithm as hmDsh EscPrRle.encodeRow
# ---------------------------------------------------------------------------
def rle_encode_row(row, pixels, bpp=3):
    row_bytes = pixels * bpp
    out = bytearray()
    s = 0
    done = 0
    while done < pixels:
        if done + 1 < pixels and row[s:s + bpp] == row[s + bpp:s + 2 * bpp]:
            rep = 2
            while (done + rep < pixels and rep < 0x81
                   and row[s + (rep - 1) * bpp:s + rep * bpp]
                   == row[s + rep * bpp:s + (rep + 1) * bpp]):
                rep += 1
            if len(out) + 1 + bpp > row_bytes:
                return None
            out.append((0xFF - rep + 2) & 0xFF)
            out += row[s:s + bpp]
            s += rep * bpp
            done += rep
        else:
            cnt = 1
            while (done + cnt + 1 < pixels and cnt < 0x80
                   and row[s + cnt * bpp:s + cnt * bpp + bpp]
                   != row[s + (cnt + 1) * bpp:s + (cnt + 2) * bpp]):
                cnt += 1
            nbytes = cnt * bpp
            if len(out) + 1 + nbytes > row_bytes:
                return None
            out.append((cnt - 1) & 0xFF)
            out += row[s:s + nbytes]
            s += nbytes
            done += cnt
    return bytes(out)


# ---------------------------------------------------------------------------
# Test page
# ---------------------------------------------------------------------------
GLYPHS = {
    'L': ['10000', '10000', '10000', '10000', '10000', '10000', '11111'],
    '3': ['11110', '00001', '00001', '01110', '00001', '00001', '11110'],
    '1': ['00100', '01100', '00100', '00100', '00100', '00100', '01110'],
    '5': ['11111', '10000', '10000', '11110', '00001', '00001', '11110'],
    'E': ['11111', '10000', '10000', '11110', '10000', '10000', '11111'],
    'S': ['01111', '10000', '10000', '01110', '00001', '00001', '11110'],
    'C': ['01110', '10001', '10000', '10000', '10000', '10001', '01110'],
    'P': ['11110', '10001', '10001', '11110', '10000', '10000', '10000'],
    'R': ['11110', '10001', '10001', '11110', '10100', '10010', '10001'],
    'O': ['01110', '10001', '10001', '10001', '10001', '10001', '01110'],
    'K': ['11110', '10010', '10100', '11000', '10100', '10010', '10001'],
    ' ': ['00000'] * 7,
}


def paint(row, x0, x1, rgb):
    row[x0 * 3:x1 * 3] = bytes(rgb) * (x1 - x0)


def text_rows(row, y, text, tx, ty, scale, rgb):
    """Paint black pixels of `text` if row y intersects it."""
    if not (ty <= y < ty + 7 * scale):
        return
    g_row = (y - ty) // scale
    adv = 6 * scale
    for i, ch in enumerate(text):
        bits = GLYPHS[ch][g_row]
        base = tx + i * adv
        for j, bit in enumerate(bits):
            if bit == '1':
                paint(row, base + j * scale, base + (j + 1) * scale, rgb)


def make_row(y, pw, ph):
    """Return RGB888 row for the A4 test page at 360 dpi."""
    row = bytearray(b'\xff' * (pw * 3))
    t = 40  # border thickness ~2.8mm
    if y < t or y >= ph - t:
        row[:] = b'\x00' * (pw * 3)
        return bytes(row)
    paint(row, 0, t, (0, 0, 0))
    paint(row, pw - t, pw, (0, 0, 0))

    # color bars: R G B C M Y K
    if 260 <= y < 760:
        colors = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (0, 255, 255),
                  (255, 0, 255), (255, 255, 0), (0, 0, 0)]
        x = 300
        for c in colors:
            paint(row, x, x + 150, c)
            x += 200
    # 50% gray block
    if 820 <= y < 1120:
        paint(row, 300, 800, (128, 128, 128))

    # text lines
    text_rows(row, y, 'L3151', 300, 1220, 46, (0, 0, 0))
    text_rows(row, y, 'ESCPR OK', 300, 1720, 46, (0, 0, 0))

    # horizontal rules
    if 2600 <= y < 2612:
        paint(row, t, pw - t, (0, 0, 0))
    if 2626 <= y < 2630:
        paint(row, t, pw - t, (0, 0, 0))

    return bytes(row)


# ---------------------------------------------------------------------------
# ESC/P-R job
# ---------------------------------------------------------------------------
DPI_CODES = {360: 0, 720: 1, 300: 2, 600: 3}


def build_job(dpi=360, quality=1, margin_side=3.0, margin_bottom=14.0):
    paper_w, paper_h = 210.0, 297.0
    paper_px_w, paper_px_h = px_ceil(paper_w, dpi), px_ceil(paper_h, dpi)
    ml = mt = mr = px_floor(margin_side, dpi)
    mb = px_floor(margin_bottom, dpi)
    pw = paper_px_w - ml - mr
    ph = paper_px_h - mt - mb

    w = Writer()
    # leave IEEE-1284.4 packet mode -> ESC @ -> REMOTE1 session -> ESC/P-R
    w.b += b'\x00\x00\x00' + b'\x1b\x01' + b'@EJL 1284.4\n@EJL     \n'
    w.b += b'\x1b@'
    w.b += b'\x1b(R' + u16le(8) + b'\x00' + b'REMOTE1'
    lt = time.localtime()
    w.remote_cmd('TI', [(lt.tm_year >> 8) & 0xFF, lt.tm_year & 0xFF, lt.tm_mon,
                        lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec])
    w.remote_cmd('JS', [0, 0, 0])
    name8 = 'L3151TST'.ljust(8)[:8]
    w.remote_cmd('JH', [0, 0, 0, 0, 0] + [ord(c) for c in name8])
    w.remote_cmd('PP', [0x01, 0xFF])
    w.b += b'\x1b\x00\x00\x00'
    w.b += b'\x1b(R' + u16le(6) + b'\x00' + b'ESCPR'

    # setq: media plain(0), quality, colorMode color(0), 0,0,0, colorPlane 0, palette len 0
    w.cmd_header('q', 'setq', 9)
    w.b += bytes([0, quality, 0, 0, 0, 0, 0]) + u16be(0)

    # setj: paper w/h, margin top/left, printable w/h, dpi code, direction
    w.cmd_header('j', 'setj', 22)
    w.b += (u32be(paper_px_w) + u32be(paper_px_h) + u16be(mt) + u16be(ml)
            + u32be(pw) + u32be(ph) + bytes([DPI_CODES.get(dpi, 0), 0]))

    # page 1
    w.cmd_header('p', 'sttp', 0)
    w.cmd_header('p', 'setn', 1)
    w.b += bytes([1])

    raw_bytes = rle_bytes = 0
    for y in range(ph):
        row = make_row(y, pw, ph)
        packed = rle_encode_row(row, pw)
        if packed is not None and len(packed) < len(row):
            comp, data = 1, packed
            rle_bytes += len(row) - len(packed)
        else:
            comp, data = 0, row
        raw_bytes += len(row)
        if len(data) > 0xFFFF:
            raise ValueError('dsnd row too long: %d' % len(data))
        w.cmd_header('d', 'dsnd', 7 + len(data))
        w.b += u16be(0) + u16be(y) + bytes([comp]) + u16be(len(data)) + data

    w.cmd_header('p', 'endp', 1)
    w.b += bytes([0])
    w.cmd_header('j', 'endj', 0)
    w.b += b'\x1b@'
    w.b += b'\x1b(R' + u16le(8) + b'\x00' + b'REMOTE1'
    w.remote_cmd('JE', [])
    w.b += b'\x1b\x00\x00\x00'

    info = dict(dpi=dpi, paper_px=(paper_px_w, paper_px_h), printable=(pw, ph),
                margins=(mt, ml, mb), raw_bytes=raw_bytes, rle_saved=rle_bytes,
                job_bytes=len(w.b))
    return bytes(w.b), info


# ---------------------------------------------------------------------------
# Windows raw spooler
# ---------------------------------------------------------------------------
class DOC_INFO_1W(ctypes.Structure):
    _fields_ = [('pDocName', wt.LPWSTR), ('pOutputFile', wt.LPWSTR), ('pDatatype', wt.LPWSTR)]


def send_raw(printer_name, data):
    spool = ctypes.WinDLL('winspool.drv', use_last_error=True)
    spool.OpenPrinterW.argtypes = [wt.LPCWSTR, ctypes.POINTER(wt.HANDLE), ctypes.c_void_p]
    spool.OpenPrinterW.restype = wt.BOOL
    spool.StartDocPrinterW.argtypes = [wt.HANDLE, wt.DWORD, ctypes.POINTER(DOC_INFO_1W)]
    spool.StartDocPrinterW.restype = wt.DWORD
    spool.StartPagePrinter.argtypes = [wt.HANDLE]
    spool.StartPagePrinter.restype = wt.BOOL
    spool.WritePrinter.argtypes = [wt.HANDLE, ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD)]
    spool.WritePrinter.restype = wt.BOOL
    spool.EndPagePrinter.argtypes = [wt.HANDLE]
    spool.EndPagePrinter.restype = wt.BOOL
    spool.EndDocPrinter.argtypes = [wt.HANDLE]
    spool.EndDocPrinter.restype = wt.BOOL
    spool.ClosePrinter.argtypes = [wt.HANDLE]
    spool.ClosePrinter.restype = wt.BOOL

    h = wt.HANDLE()
    if not spool.OpenPrinterW(printer_name, ctypes.byref(h), None):
        raise ctypes.WinError(ctypes.get_last_error())

    doc = DOC_INFO_1W('ESC/P-R test (L3151)', None, 'RAW')
    job_id = spool.StartDocPrinterW(h, 1, ctypes.byref(doc))
    if not job_id:
        err = ctypes.get_last_error()
        spool.ClosePrinter(h)
        raise ctypes.WinError(err)
    try:
        if not spool.StartPagePrinter(h):
            raise ctypes.WinError(ctypes.get_last_error())
        buf = (ctypes.c_char * len(data)).from_buffer_copy(data)
        written = wt.DWORD(0)
        if not spool.WritePrinter(h, ctypes.cast(buf, ctypes.c_void_p), len(data),
                                  ctypes.byref(written)):
            raise ctypes.WinError(ctypes.get_last_error())
        if not spool.EndPagePrinter(h):
            raise ctypes.WinError(ctypes.get_last_error())
    finally:
        if not spool.EndDocPrinter(h):
            err = ctypes.get_last_error()
            spool.ClosePrinter(h)
            raise ctypes.WinError(err)
        spool.ClosePrinter(h)
    return job_id, written.value


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--printer', default=None,
                    help='Windows printer queue name (as shown in "Printers & scanners"), '
                         'e.g. "EPSON L3150 Series"; only needed with --send')
    ap.add_argument('--dpi', type=int, default=360)
    ap.add_argument('--quality', type=int, default=1, help='0 draft, 1 normal, 2 high')
    ap.add_argument('--out', default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                  'escpr_test_job.bin'))
    ap.add_argument('--send', action='store_true')
    args = ap.parse_args()
    if args.send and not args.printer:
        ap.error('--send needs --printer "<printer queue name>"')

    job, info = build_job(dpi=args.dpi, quality=args.quality)
    print('job bytes       :', info['job_bytes'])
    print('dpi / printable :', info['dpi'], info['printable'])
    print('raw rgb bytes   :', info['raw_bytes'], ' RLE saved:', info['rle_saved'])
    print('first 64 bytes  :', job[:64].hex(' '))
    with open(args.out, 'wb') as f:
        f.write(job)
    print('saved           :', args.out)

    if args.send:
        job_id, written = send_raw(args.printer, job)
        print('spooled job id  :', job_id, ' bytes written:', written)


if __name__ == '__main__':
    sys.exit(main())
