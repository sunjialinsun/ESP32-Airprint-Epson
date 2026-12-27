#!/usr/bin/env python3
"""Compare the C driver's ESC/P-R job with the Python job proven on the L3151.

Parses both byte streams, checks framing/setq/setj, decodes the dsnd rows and
reports the bounding box of any pixel differences (expected: only the K glyph,
whose 5x7 bitmap was improved between the two generators).
"""
import struct
import sys


def parse_ep(job):
    p = 0
    info = {"rows": {}}

    def expect(b):
        nonlocal p
        assert job[p:p + len(b)] == b, (p, job[p:p + 16].hex(), b.hex())
        p += len(b)

    # leave packet mode + ESC @
    expect(b"\x00\x00\x00\x1b\x01" + b"@EJL 1284.4\n@EJL     \n" + b"\x1b@")
    # enter REMOTE1
    expect(b"\x1b(R" + struct.pack("<H", 8) + b"\x00REMOTE1")
    # TI
    assert job[p:p + 2] == b"TI"
    ln = struct.unpack_from("<H", job, p + 2)[0]
    info["ti"] = job[p + 6:p + 6 + ln - 1]
    p += 4 + ln
    # JS
    assert job[p:p + 2] == b"JS"
    ln = struct.unpack_from("<H", job, p + 2)[0]
    info["js"] = job[p:p + 4 + ln]
    p += 4 + ln
    # JH
    assert job[p:p + 2] == b"JH"
    ln = struct.unpack_from("<H", job, p + 2)[0]
    assert ln == 14
    info["jh"] = job[p + 6:p + 4 + ln]
    p += 4 + ln
    # PP
    assert job[p:p + 2] == b"PP"
    ln = struct.unpack_from("<H", job, p + 2)[0]
    info["pp"] = job[p:p + 4 + ln]
    p += 4 + ln
    expect(b"\x1b\x00\x00\x00")
    expect(b"\x1b(R" + struct.pack("<H", 6) + b"\x00ESCPR")
    # setq / setj
    assert job[p:p + 10] == b"\x1b" + b"q" + struct.pack("<I", 9) + b"setq"
    info["setq"] = job[p:p + 10 + 9]
    p += 19
    assert job[p:p + 10] == b"\x1b" + b"j" + struct.pack("<I", 22) + b"setj"
    info["setj"] = job[p:p + 10 + 22]
    p += 32
    # sttp / setn
    expect(b"\x1b" + b"p" + struct.pack("<I", 0) + b"sttp")
    assert job[p:p + 10] == b"\x1b" + b"p" + struct.pack("<I", 1) + b"setn"
    info["setn"] = job[p + 10]
    p += 11

    # rows
    while True:
        assert job[p:p + 10] == b"\x1b" + b"d" + struct.pack("<I", struct.unpack_from("<I", job, p + 2)[0]) + b"dsnd", hex(p)
        plen = struct.unpack_from("<I", job, p + 2)[0]
        q = p + 10
        x, y, comp, dlen = struct.unpack_from(">HHBH", job, q)
        assert x == 0
        data = job[q + 7:q + 7 + dlen]
        assert len(data) == dlen
        info["rows"][y] = (comp, data)
        p = q + 7 + dlen
        if job[p:p + 10] == b"\x1b" + b"p" + struct.pack("<I", 1) + b"endp":
            info["endp"] = job[p + 10]
            p += 11
            break
    # endj + trailing
    assert job[p:p + 10] == b"\x1b" + b"j" + struct.pack("<I", 0) + b"endj"
    p += 10
    expect(b"\x1b@")
    expect(b"\x1b(R" + struct.pack("<H", 8) + b"\x00REMOTE1")
    expect(b"JE" + struct.pack("<H", 1) + b"\x00")
    expect(b"\x1b\x00\x00\x00")
    assert p == len(job), (p, len(job))
    return info


def decode_row(w, comp, data):
    if comp == 0:
        row = data
    else:
        out = bytearray()
        i = 0
        while i < len(data):
            n = data[i]
            i += 1
            if n < 0x80:
                cnt = n + 1
                out += data[i:i + cnt * 3]
                i += cnt * 3
            else:
                cnt = 257 - n
                out += data[i:i + 3] * cnt
                i += 3
        row = bytes(out)
    assert len(row) == w * 3, (comp, len(row), w)
    return row


def main():
    a = parse_ep(open(sys.argv[1], "rb").read())
    b = parse_ep(open(sys.argv[2], "rb").read())
    for k in ("setq", "setj", "js", "pp"):
        same = a[k] == b[k]
        print(f"{k:5}: {'same' if same else 'DIFF'}  {a[k].hex() if k in ('setq','setj') else ''}")
        assert same, k
    print("jh   : py=%r c=%r (job name only)" % (a["jh"].split(b"\x00")[0], b["jh"]))
    print("setn :", a["setn"], b["setn"], " endp:", a["endp"], b["endp"])
    pa = struct.unpack_from(">IIHHII", a["setj"], 10)
    paper_w, paper_h, mt, ml, pw, ph = pa
    print("printable:", pw, "x", ph, " rows:", len(a["rows"]), len(b["rows"]))
    assert len(a["rows"]) == len(b["rows"]) == ph
    diffs = []
    for y in range(ph):
        ra = decode_row(pw, *a["rows"][y])
        rb = decode_row(pw, *b["rows"][y])
        if ra != rb:
            x0 = pw
            x1 = -1
            for x in range(pw):
                if ra[x * 3:x * 3 + 3] != rb[x * 3:x * 3 + 3]:
                    x0 = min(x0, x)
                    x1 = max(x1, x)
            diffs.append((y, x0, x1))
    if diffs:
        ys = [d[0] for d in diffs]
        xs0 = min(d[1] for d in diffs)
        xs1 = max(d[2] for d in diffs)
        print("pixel differences: %d rows, y=%d..%d, x=%d..%d" % (len(diffs), min(ys), max(ys), xs0, xs1))
        in_k = all(1720 <= d[0] < 1720 + 7 * 46 and 2232 <= d[1] and d[2] <= 2232 + 5 * 46 for d in diffs)
        print("all inside the K glyph box (y 1720..2041, x 2232..2461):", in_k)
        assert in_k
    else:
        print("all rows identical")
    print("PASS")


if __name__ == "__main__":
    main()
