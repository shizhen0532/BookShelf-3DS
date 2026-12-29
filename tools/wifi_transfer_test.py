#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
wifi_transfer_test.py - host-side self test for BookShelf 3DS v1.7 "WiFi 传书".

This script does NOT run any C code (the project has no host C compiler).  It
contains a Python reference implementation that is a line-by-line mirror of
source/qr.c (QR Code Model 2, byte mode, ECC M, versions 1-10, mask 0) and of
the pure request-parsing logic in source/wifi_transfer.c.  It then:

  1. cross-checks the QR encoder matrix bit-for-bit against the locally
     installed `qrcode` library (python, qrcode 8.2 + Pillow);
  2. verifies the static tables embedded in source/qr.c by parsing the C file
     (catches typo bugs that a Python-only test would miss);
  3. verifies the qrSelfTest() reference hashes embedded in source/qr.c match
     the reference matrix (so the emulator/real-device run can self-check the
     real C encoder with qrSelfTest() and the value is trustworthy);
  4. unit-tests the HTTP request parsing / security filtering / response
     formatting logic (the same edge cases are implemented in C);
  5. writes QR preview PNGs (with the mandated 4-module quiet zone) into
     cache\\v17\\wifi\\ for visual review.

Run:  python .\\tools\\wifi_transfer_test.py
Exit code 0 = all checks passed.
"""

import os
import random
import re
import sys
from html.parser import HTMLParser

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
CACHE = os.path.join(".", "cache", "v17", "wifi")
QR_C_PATH = os.path.join(PROJECT, "source", "qr.c")
WIFI_C_PATH = os.path.join(PROJECT, "source", "wifi_transfer.c")

FAILS = []
CHECKS = 0


def check(cond, what):
    global CHECKS
    CHECKS += 1
    if not cond:
        FAILS.append(what)
        print("  FAIL: " + what)
    return cond


# =============================================================================
# 1. QR Code Model 2 reference encoder -- exact mirror of source/qr.c
# =============================================================================

QR_MAX_VERSION = 10
QR_MAX_MODULES = 57          # version 10: 4*10+17
QR_BUF_MODULES = 64          # QrCode.modules[64][64] in the C contract

# ECC level M format bits (L=01, M=00, Q=11, H=10)
QR_ECC_M = 0
QR_MASK = 0                  # fixed mask pattern 0, as documented in qr.h

# data codewords per version, bytes (v1..v10, index 0 unused)
QR_DATA_CW = [0, 16, 28, 44, 64, 86, 108, 124, 154, 182, 216]
QR_TOTAL_CW = [0, 26, 44, 70, 100, 134, 172, 196, 242, 292, 346]
# number of RS blocks and the data codeword count of each block
QR_BLOCK_DATA = [
    None,
    [16],
    [28],
    [44],
    [32, 32],
    [43, 43],
    [27, 27, 27, 27],
    [31, 31, 31, 31],
    [38, 38, 39, 39],
    [36, 36, 36, 37, 37],
    [43, 43, 43, 43, 44],
]
# alignment pattern centre positions per version
QR_ALIGN = [
    None,
    [],
    [6, 18],
    [6, 22],
    [6, 26],
    [6, 30],
    [6, 34],
    [6, 22, 38],
    [6, 24, 42],
    [6, 26, 46],
    [6, 28, 50],
]

G15 = (1 << 10) | (1 << 8) | (1 << 5) | (1 << 4) | (1 << 2) | (1 << 1) | (1 << 0)
G18 = ((1 << 12) | (1 << 11) | (1 << 10) | (1 << 9) | (1 << 8) |
       (1 << 5) | (1 << 2) | (1 << 0))
G15_MASK = (1 << 14) | (1 << 12) | (1 << 10) | (1 << 4) | (1 << 1)

PAD0 = 0xEC
PAD1 = 0x11


def _bch_digit(data):
    digit = 0
    while data:
        digit += 1
        data >>= 1
    return digit


def bch_type_info(data):
    d = data << 10
    while _bch_digit(d) - _bch_digit(G15) >= 0:
        d ^= G15 << (_bch_digit(d) - _bch_digit(G15))
    return ((data << 10) | d) ^ G15_MASK


def bch_type_number(data):
    d = data << 12
    while _bch_digit(d) - _bch_digit(G18) >= 0:
        d ^= G18 << (_bch_digit(d) - _bch_digit(G18))
    return (data << 12) | d


class _Gf:
    """GF(256) with primitive polynomial 0x11D, generated at runtime (same as C)."""
    EXP = [0] * 512
    LOG = [0] * 256
    ready = False

    @classmethod
    def init(cls):
        if cls.ready:
            return
        x = 1
        for i in range(255):
            cls.EXP[i] = x
            cls.LOG[x] = i
            x <<= 1
            if x & 0x100:
                x ^= 0x11D
        for i in range(255, 512):
            cls.EXP[i] = cls.EXP[i - 255]
        cls.ready = True

    @classmethod
    def mul(cls, a, b):
        if a == 0 or b == 0:
            return 0
        return cls.EXP[cls.LOG[a] + cls.LOG[b]]


def rs_generator(ec_len):
    """RS generator polynomial coefficients, gen[0] = 1 (monic), length ec_len+1.
    gen[0..ec_len] are the coefficients from the highest power down to x^0."""
    _Gf.init()
    gen = [0] * (ec_len + 1)
    gen[0] = 1
    deg = 0
    for i in range(ec_len):
        e = _Gf.EXP[i]
        # Q(x) = (x + e) * P(x), descending in place:
        #   Q[j] = P[j] ^ e*P[j-1]  (j=1..deg), Q[deg+1] = e*P[deg]
        gen[deg + 1] = _Gf.mul(gen[deg], e)
        for j in range(deg, 0, -1):
            gen[j] = gen[j] ^ _Gf.mul(gen[j - 1], e)
        deg += 1
    return gen


def rs_encode(data, ec_len):
    """Reed-Solomon remainder (ec_len bytes) for one block."""
    gen = rs_generator(ec_len)
    rem = [0] * ec_len
    for b in data:
        factor = b ^ rem[0]
        del rem[0]
        rem.append(0)
        if factor:
            for j in range(ec_len):
                rem[j] ^= _Gf.mul(gen[j + 1], factor)
    return rem


class QrCode:
    """Mirror of the C QrCode struct: size (modules per side) + module bitmap."""
    __slots__ = ("size", "modules")

    def __init__(self):
        self.size = 0
        self.modules = [[0] * QR_BUF_MODULES for _ in range(QR_BUF_MODULES)]


class _Bits:
    __slots__ = ("bits",)

    def __init__(self):
        self.bits = []

    def put(self, value, nbits):
        for i in range(nbits):
            self.bits.append((value >> (nbits - 1 - i)) & 1)

    def __len__(self):
        return len(self.bits)


def qr_byte_capacity(version):
    """Byte-mode ECC-M payload capacity for a version (v1..v10)."""
    count_bits = 8 if version < 10 else 16
    return (QR_DATA_CW[version] * 8 - 4 - count_bits) // 8


def qr_version_for(nchars):
    """Smallest version 1..10 whose byte-mode payload fits; 0 if none."""
    for v in range(1, QR_MAX_VERSION + 1):
        count_bits = 8 if v < 10 else 16
        need = 4 + count_bits + 8 * nchars
        if need <= QR_DATA_CW[v] * 8:
            return v
    return 0


def qr_encode(text):
    """Mirror of qrEncode(): returns QrCode or None on empty/too-long input."""
    if isinstance(text, str):
        data = text.encode("utf-8")
    else:
        data = bytes(text)
    if len(data) == 0:
        return None
    version = qr_version_for(len(data))
    if version == 0:
        return None
    size = version * 4 + 17

    # ---- 1. bit stream: mode 0100, character count, data bytes ----
    bits = _Bits()
    bits.put(0b0100, 4)
    bits.put(len(data), 8 if version < 10 else 16)
    for b in data:
        bits.put(b, 8)

    bit_limit = QR_DATA_CW[version] * 8
    if len(bits) > bit_limit:
        return None
    # terminator (up to 4 zero bits), byte alignment, 0xEC/0x11 padding
    for _ in range(min(bit_limit - len(bits), 4)):
        bits.bits.append(0)
    while len(bits) % 8:
        bits.bits.append(0)
    cw_bytes = []
    for i in range(0, len(bits.bits), 8):
        v = 0
        for b in bits.bits[i:i + 8]:
            v = (v << 1) | b
        cw_bytes.append(v)
    pad = 0
    while len(cw_bytes) < QR_DATA_CW[version]:
        cw_bytes.append(PAD0 if pad % 2 == 0 else PAD1)
        pad += 1

    # ---- 2. split into blocks + Reed-Solomon EC bytes ----
    block_data = QR_BLOCK_DATA[version]
    ec_len = (QR_TOTAL_CW[version] - sum(block_data)) // len(block_data)
    dc_blocks, ec_blocks = [], []
    offset = 0
    for dc_count in block_data:
        block = cw_bytes[offset:offset + dc_count]
        offset += dc_count
        dc_blocks.append(block)
        ec_blocks.append(rs_encode(block, ec_len))

    # ---- 3. interleave ----
    final = []
    max_dc = max(block_data)
    for i in range(max_dc):
        for block in dc_blocks:
            if i < len(block):
                final.append(block[i])
    for i in range(ec_len):
        for block in ec_blocks:
            final.append(block[i])
    if len(final) != QR_TOTAL_CW[version]:
        return None

    # ---- 4. build the module matrix (mirror of qr.c buildMatrix) ----
    mod = [[0] * size for _ in range(size)]
    fn = [[0] * size for _ in range(size)]

    def set_fn(r, c, dark):
        mod[r][c] = 1 if dark else 0
        fn[r][c] = 1

    # finder patterns + separators (same clipped -1..7 loop as the reference lib)
    for br, bc in ((0, 0), (0, size - 7), (size - 7, 0)):
        for r in range(-1, 8):
            rr = br + r
            if rr < 0 or rr >= size:
                continue
            for c in range(-1, 8):
                cc = bc + c
                if cc < 0 or cc >= size:
                    continue
                dark = ((0 <= r <= 6 and c in (0, 6)) or
                        (0 <= c <= 6 and r in (0, 6)) or
                        (2 <= r <= 4 and 2 <= c <= 4))
                set_fn(rr, cc, dark)

    # alignment patterns
    pos = QR_ALIGN[version]
    for row in pos:
        for col in pos:
            if fn[row][col]:
                continue
            for r in range(-2, 3):
                for c in range(-2, 3):
                    dark = (r == -2 or r == 2 or c == -2 or c == 2 or
                            (r == 0 and c == 0))
                    set_fn(row + r, col + c, dark)

    # timing patterns
    for r in range(8, size - 8):
        if not fn[r][6]:
            set_fn(r, 6, r % 2 == 0)
    for c in range(8, size - 8):
        if not fn[6][c]:
            set_fn(6, c, c % 2 == 0)

    # format info (ECC M, mask 0) -- two copies, same loops as the reference lib
    fmt_bits = bch_type_info((QR_ECC_M << 3) | QR_MASK)
    for i in range(15):
        bit = ((fmt_bits >> i) & 1) == 1
        if i < 6:
            set_fn(i, 8, bit)
        elif i < 8:
            set_fn(i + 1, 8, bit)
        else:
            set_fn(size - 15 + i, 8, bit)
    for i in range(15):
        bit = ((fmt_bits >> i) & 1) == 1
        if i < 8:
            set_fn(8, size - i - 1, bit)
        elif i < 9:
            set_fn(8, 15 - i - 1 + 1, bit)
        else:
            set_fn(8, 15 - i - 1, bit)
    set_fn(size - 8, 8, True)   # dark module

    # version info (v7+): two 3x6 blocks
    if version >= 7:
        ver_bits = bch_type_number(version)
        for i in range(18):
            bit = ((ver_bits >> i) & 1) == 1
            set_fn(i // 3, i % 3 + size - 8 - 3, bit)
        for i in range(18):
            bit = ((ver_bits >> i) & 1) == 1
            set_fn(i % 3 + size - 8 - 3, i // 3, bit)

    # data placement: bottom-right zigzag, skip the vertical timing column
    inc = -1
    row = size - 1
    bit_index = 7
    byte_index = 0
    data_len = len(final)
    col = size - 1
    while col >= 1:
        cc = col - 1 if col <= 6 else col
        while True:
            for c in (cc, cc - 1):
                if not fn[row][c]:
                    dark = False
                    if byte_index < data_len:
                        dark = ((final[byte_index] >> bit_index) & 1) == 1
                    if (row + c) % 2 == 0:      # mask pattern 0
                        dark = not dark
                    mod[row][c] = 1 if dark else 0
                    bit_index -= 1
                    if bit_index == -1:
                        byte_index += 1
                        bit_index = 7
            row += inc
            if row < 0 or row >= size:
                row -= inc
                inc = -inc
                break
        col -= 2

    qr = QrCode()
    qr.size = size
    for r in range(size):
        for c in range(size):
            qr.modules[r][c] = mod[r][c]
    return qr


def qr_hash(qr):
    """FNV-1a 32-bit over size (LE16) + every module bit; mirror of qr.c qrHash()."""
    h = 0x811C9DC5

    def mix(b):
        nonlocal h
        h ^= b & 0xFF
        h = (h * 0x01000193) & 0xFFFFFFFF

    mix(qr.size & 0xFF)
    mix((qr.size >> 8) & 0xFF)
    for r in range(qr.size):
        for c in range(qr.size):
            mix(1 if qr.modules[r][c] else 0)
    return h


# self-test cases embedded (as C string literals + hashes) in source/qr.c
QR_SELFTEST_CASES = [
    "http://192.168.1.116:8080/",
    "http://abc:8080/" + ("x" * 190),
]


def expected_selftest_hashes():
    out = []
    for text in QR_SELFTEST_CASES:
        qr = qr_encode(text)
        if qr is None:
            return None
        out.append(qr_hash(qr))
    return out


# =============================================================================
# 2. HTTP logic mirror -- exact mirror of the pure helpers in wifi_transfer.c
# =============================================================================

BOOK_ROOTS = ["sdmc:/books", "sdmc:/novels", "sdmc:/小说",
              "sdmc:/3ds/Reader/books"]

BOOK_EXTS = (".epub", ".txt", ".cbz", ".zip")
MAX_UPLOAD_BYTES = 200 * 1024 * 1024


def http_url_decode(s):
    """Mirror of httpUrlDecode(): '%XX' -> byte, '+' -> space, malformed kept.

    Input is the raw (ASCII) query text; output is bytes.  '%00' decodes to a
    NUL byte and is kept: callers must reject NUL-containing results.
    """
    if isinstance(s, str):
        s = s.encode("utf-8")
    out = bytearray()
    i = 0
    n = len(s)
    while i < n:
        if s[i] == 0x25 and i + 2 < n:      # '%'
            hi = _hexval(chr(s[i + 1]) if s[i + 1] < 0x80 else "")
            lo = _hexval(chr(s[i + 2]) if s[i + 2] < 0x80 else "")
            if hi >= 0 and lo >= 0:
                out.append((hi << 4) | lo)
                i += 3
                continue
        if s[i] == 0x2B:                    # '+'
            out.append(0x20)
        else:
            out.append(s[i])
        i += 1
    return bytes(out)


def _hexval(ch):
    if "0" <= ch <= "9":
        return ord(ch) - ord("0")
    if "a" <= ch <= "f":
        return ord(ch) - ord("a") + 10
    if "A" <= ch <= "F":
        return ord(ch) - ord("A") + 10
    return -1


def http_url_encode(raw):
    """Percent-encode bytes for use in a query value or HTML attribute."""
    out = []
    for b in raw:
        if (ord("a") <= b <= ord("z") or ord("A") <= b <= ord("Z") or
                ord("0") <= b <= ord("9") or b in b"-_.~/@"):
            out.append(chr(b))
        else:
            out.append("%%%02X" % b)
    return "".join(out)


def _utf8_truncate(buf, cap):
    """Truncate UTF-8 bytes to <= cap bytes without cutting a sequence."""
    buf = bytes(buf[:cap])
    while buf:
        # find start of the last sequence
        i = len(buf) - 1
        while i > 0 and (buf[i] & 0xC0) == 0x80:
            i -= 1
        lead = buf[i]
        if lead < 0x80:
            need = 1
        elif (lead & 0xE0) == 0xC0:
            need = 2
        elif (lead & 0xF0) == 0xE0:
            need = 3
        elif (lead & 0xF8) == 0xF0:
            need = 4
        else:
            need = 1
        if len(buf) - i >= need:
            return buf
        buf = buf[:i]
    return b""


def sanitize_filename(name):
    """Exact mirror of sanitizeFilename() in source/wifi_transfer.c.

    Operates on bytes (the URL-decoded upload name is UTF-8).  Returns b""
    when nothing safe remains.  Rejects '.', '..', empty; strips leading
    blanks/dots and trailing blanks; truncates to 200 bytes on a UTF-8
    sequence boundary.
    """
    if isinstance(name, str):
        name = name.encode("utf-8")
    base = name.replace(b"\\", b"/").split(b"/")[-1]
    safe = bytearray()
    for b in base:
        if b in b'/\\:*?"<>|' or b < 0x20 or b == 0x7F:
            safe.append(0x5F)           # '_'
        else:
            safe.append(b)
    n = len(safe)
    begin = 0
    while True:
        while begin < n and safe[begin] in (0x20, 0x09):
            begin += 1
        if begin < n and safe[begin] == 0x2E:   # '.'
            begin += 1
            continue
        break
    end = n
    while end > begin and safe[end - 1] in (0x20, 0x09):
        end -= 1
    if end <= begin:
        return b""
    return _utf8_truncate(bytes(safe[begin:end]), 200)


def path_allowed_for_download(path):
    """Mirror of pathAllowedForDownload(): must be an absolute sdmc path inside
    one of the book roots, no NUL, no '..' segment, no '\\'."""
    if isinstance(path, str):
        path = path.encode("utf-8")
    if b"\x00" in path:
        return False
    if not path.startswith(b"sdmc:/"):
        return False
    if b"\\" in path:
        return False
    if b".." in path.split(b"/"):
        return False
    for root in BOOK_ROOTS:
        r = root.encode("utf-8")
        if path == r:
            continue
        if path.startswith(r + b"/"):
            return True
    return False


def content_type_for(path):
    lower = path.lower()
    if lower.endswith(".epub"):
        return "application/epub+zip"
    if lower.endswith(".txt"):
        return "text/plain; charset=utf-8"
    if lower.endswith(".cbz") or lower.endswith(".zip"):
        return "application/zip"
    return "application/octet-stream"


def parse_request_line(line):
    """Mirror of parseRequestLine(): 'METHOD SP TARGET SP HTTP/1.x'.
    HTTP/1.1 and HTTP/1.0 are accepted.  Returns (method, target) or
    (None, None)."""
    parts = line.split(" ")
    if len(parts) != 3:
        return None, None
    method, target, proto = parts
    if proto not in ("HTTP/1.1", "HTTP/1.0"):
        return None, None
    if not method or not target:
        return None, None
    return method, target


def origin_form_target(target):
    """Mirror of originFormTarget(): rewrite absolute-form to origin-form."""
    for scheme in ("http://", "https://"):
        if target.startswith(scheme):
            slash = target.find("/", len(scheme))
            return target[slash:] if slash >= 0 else ""
    return target


def split_target(target):
    """target -> (path, query) where query is None when absent."""
    q = target.find("?")
    if q < 0:
        return target, None
    return target[:q], target[q + 1:]


def query_param(query, key):
    """Mirror of queryParam(): first 'key=' value, url-decoded; None if absent."""
    if query is None:
        return None
    for part in query.split("&"):
        eq = part.find("=")
        k = part if eq < 0 else part[:eq]
        if k == key:
            v = "" if eq < 0 else part[eq + 1:]
            return http_url_decode(v)
    return None


def parse_content_length(value):
    """Exact mirror of the Content-Length parser in parseHeaders().

    Leading/trailing spaces and tabs are allowed; inner blanks are NOT.
    Numbers above 0xFFFFFFFFFFFF are rejected.  Returns (ok, n).
    """
    n = len(value)
    b = 0
    while b < n and value[b] in " \t":
        b += 1
    e = n
    while e > b and value[e - 1] in " \t":
        e -= 1
    if e <= b:
        return False, 0
    v = 0
    for ch in value[b:e]:
        if not ("0" <= ch <= "9"):
            return False, 0
        v = v * 10 + (ord(ch) - ord("0"))
        if v > 0xFFFFFFFFFFFF:
            return False, 0
    return True, v


def http_response(status, content_type, body, extra_headers=None, keep_close=True):
    """Mirror of the C response builders (format checked in the tests)."""
    reason = {200: "OK", 204: "No Content", 400: "Bad Request",
              403: "Forbidden", 404: "Not Found", 405: "Method Not Allowed",
              411: "Length Required", 413: "Payload Too Large",
              414: "URI Too Long", 500: "Internal Server Error",
              501: "Not Implemented"}[status]
    head = ["HTTP/1.1 %d %s" % (status, reason)]
    if content_type:
        head.append("Content-Type: " + content_type)
    head.append("Content-Length: %d" % len(body))
    if keep_close:
        head.append("Connection: close")
    head.append("Cache-Control: no-store")
    if extra_headers:
        head.extend(extra_headers)
    return ("\r\n".join(head) + "\r\n\r\n").encode("latin-1") + body


def validate_response(raw, expect_status=None, expect_body=None):
    """Parse one HTTP/1.1 response the way a browser would; return (status, headers, body)."""
    sep = raw.find(b"\r\n\r\n")
    check(sep >= 0, "response has header/body separator")
    if sep < 0:
        return None, {}, b""
    head = raw[:sep].decode("latin-1")
    body = raw[sep + 4:]
    lines = head.split("\r\n")
    m = re.match(r"^HTTP/1\.1 (\d{3}) ([A-Za-z0-9 ]+)$", lines[0])
    check(m is not None, "status line well formed: %r" % lines[0])
    if not m:
        return None, {}, body
    status = int(m.group(1))
    headers = {}
    for line in lines[1:]:
        check(":" in line, "header line has colon: %r" % line)
        k, v = line.split(":", 1)
        check(k == k.strip(), "header name has no trailing space: %r" % k)
        headers[k.strip().lower()] = v.strip()
    if expect_status is not None:
        check(status == expect_status,
              "status is %d (got %d)" % (expect_status, status))
    if "content-length" in headers:
        check(int(headers["content-length"]) == len(body),
              "Content-Length matches body (%s vs %d)" %
              (headers["content-length"], len(body)))
    else:
        check(expect_body == b"", "only empty bodies omit Content-Length")
    if expect_body is not None:
        check(body == expect_body, "body matches")
    return status, headers, body


# =============================================================================
# 3. tests
# =============================================================================

def test_qr_against_qrcode_lib():
    try:
        import qrcode
        from qrcode import util as qr_util
        from qrcode.constants import ERROR_CORRECT_M
    except Exception as exc:  # pragma: no cover
        check(False, "python qrcode library importable (%s)" % exc)
        return
    print("[QR] cross-checking C-algorithm mirror against qrcode library ...")

    def lib_matrix(text, version):
        raw = text if isinstance(text, bytes) else text.encode("utf-8")
        qr = qrcode.QRCode(version=version, error_correction=ERROR_CORRECT_M,
                           border=0, mask_pattern=QR_MASK)
        qr.add_data(qr_util.QRData(raw, mode=qr_util.MODE_8BIT_BYTE,
                                   check_data=False))
        qr.make(fit=False)
        return [[1 if m else 0 for m in row] for row in qr.get_matrix()]

    cases = []
    # every version: exact capacity, capacity-1, first length needing it, URL
    for v in range(1, QR_MAX_VERSION + 1):
        cap_max = qr_byte_capacity(v)
        first_len = 1 if v == 1 else qr_byte_capacity(v - 1) + 1
        cases.append((v, "A" * cap_max))
        cases.append((v, "B" * (cap_max - 1)))
        cases.append((v, "C" * first_len))
        # a plausible URL-style payload padded/truncated to exactly the capacity
        base = "http://192.168.%d.%d:8080/" % (v * 3, v * 7)
        url = base + "x" * max(0, cap_max - len(base))
        cases.append((v, url[:cap_max]))
    # fixed real-world URLs (the ones wifiTransferUrl() will produce)
    cases += [(None, "http://192.168.1.116:8080/"),
              (None, "http://10.0.0.1:8080/"),
              (None, "http://172.16.31.200:8080/"),
              (None, "http://255.255.255.255:8080/")]
    # byte-value coverage across the whole 1..213 range (single-byte encoding,
    # exactly the version-10 capacity)
    cases.append((None, bytes(range(1, 214))))
    # random ASCII strings of many lengths
    rnd = random.Random(7)
    for _ in range(60):
        n = rnd.randrange(1, 214)
        txt = "".join(chr(rnd.randrange(21, 127)) for _ in range(n))
        cases.append((None, txt))

    ncmp = 0
    for forced_version, payload in cases:
        if isinstance(payload, bytes):
            raw = payload
        else:
            raw = payload.encode("utf-8")
        v = qr_version_for(len(raw))
        if v == 0:
            check(False, "payload len %d should fit v10" % len(raw))
            continue
        if forced_version is not None:
            check(v == forced_version,
                  "version selection len=%d -> v%d (expected v%d)" %
                  (len(raw), v, forced_version))
            if v != forced_version:
                continue
        mine = qr_encode(raw)
        if not check(mine is not None and mine.size == v * 4 + 17,
                     "qr_encode len=%d size" % len(raw)):
            continue
        lib = lib_matrix(payload, v)
        if not check(len(lib) == mine.size, "lib matrix size"):
            continue
        diff = 0
        for r in range(mine.size):
            for c in range(mine.size):
                if (1 if mine.modules[r][c] else 0) != lib[r][c]:
                    diff += 1
        if not check(diff == 0, "matrix identical to qrcode lib (len=%d v=%d, %d diffs)"
                     % (len(raw), v, diff)):
            print("    first diff rows:", [
                r for r in range(mine.size)
                if any((1 if mine.modules[r][c] else 0) != lib[r][c]
                       for c in range(mine.size))][:5])
        ncmp += 1
    print("  [ok] %d QR matrices bit-identical to qrcode lib" % ncmp)

    # capacity boundary
    check(qr_encode("x" * 213) is not None, "213 bytes fits v10-M")
    check(qr_encode("x" * 214) is None, "214 bytes rejected")
    check(qr_encode("") is None, "empty string rejected")
    check([qr_byte_capacity(v) for v in range(1, 11)] ==
          [14, 26, 42, 62, 84, 106, 122, 152, 180, 213],
          "byte-mode capacity table")


def test_qr_self_test_hashes():
    print("[QR] self-test reference hashes ...")
    hashes = expected_selftest_hashes()
    check(hashes is not None, "reference self-test encodes")
    if hashes is None:
        return
    check(len(hashes) == len(QR_SELFTEST_CASES), "self-test case count")
    for text, h in zip(QR_SELFTEST_CASES, hashes):
        print("  case len=%-3d v=%-2d hash=0x%08X  %r" %
              (len(text), qr_version_for(len(text)), h, text[:40]))
    return hashes


def _parse_c_uchar_matrix(csrc, name):
    """Parse `static const unsigned char|short name[..] = { ... }` into rows.
    Supports both 2D (inner braces) and 1D (flat list, returned as one row)."""
    m = re.search(r"static\s+const\s+unsigned\s+(?:char|short)\s+" + re.escape(name) +
                  r"\s*\[[^\]]*\]\s*=\s*\{(.*?)\};", csrc, re.S)
    if not m:
        return None
    body = m.group(1)
    rows = []
    for rm in re.finditer(r"\{([^{}]*)\}", body):
        rows.append([int(x) for x in re.findall(r"\d+", rm.group(1))])
    if not rows:
        rows.append([int(x) for x in re.findall(r"\d+", body)])
    return rows


def _parse_c_u32_array(csrc, name):
    m = re.search(r"static\s+const\s+u32\s+" + re.escape(name) +
                  r"\s*\[[^\]]*\]\s*=\s*\{(.*?)\};", csrc, re.S)
    if not m:
        return None
    return [int(x, 0) for x in re.findall(r"0x[0-9A-Fa-f]+|\d+", m.group(1))]


def test_qr_c_tables(hashes):
    print("[QR] verifying static tables in source/qr.c ...")
    if not os.path.exists(QR_C_PATH):
        check(False, "source/qr.c exists")
        return
    src = open(QR_C_PATH, "r", encoding="utf-8").read()

    # capacities / data codewords
    data_cw = _parse_c_uchar_matrix(src, "s_qrDataCw")
    if data_cw is not None:
        flat = [x for row in data_cw for x in row]
        check(flat[:11] == QR_DATA_CW,
              "s_qrDataCw matches spec %r" % (flat[:11],))
    total_cw = _parse_c_uchar_matrix(src, "s_qrTotalCw")
    if total_cw is not None:
        flat = [x for row in total_cw for x in row]
        check(flat[:11] == QR_TOTAL_CW, "s_qrTotalCw matches spec")

    blocks = _parse_c_uchar_matrix(src, "s_qrBlockData")
    if blocks is not None:
        got = [[x for x in row if x] for row in blocks]
        want = [[x for x in (v or [])] for v in QR_BLOCK_DATA]
        check(got == want, "s_qrBlockData matches spec: got %r" % (got,))

    align = _parse_c_uchar_matrix(src, "s_qrAlign")
    if align is not None:
        got = [[x for x in row] for row in align]
        want = [[x for x in (v or [])] for v in QR_ALIGN]
        # trailing zeros are padding in C; compare non-zero prefix
        got = [[x for x in row if x] for row in got]
        check(got == want, "s_qrAlign matches spec: got %r" % (got,))

    # remainder bits table (v1..v10): 0,0,7,7,7,7,7,0,0,0
    rem = _parse_c_uchar_matrix(src, "s_qrRemainder")
    if rem is not None:
        flat = [x for row in rem for x in row]
        check(flat[:11] == [0, 0, 7, 7, 7, 7, 7, 0, 0, 0, 0],
              "s_qrRemainder matches the standard: %r" % (flat[:11],))

    # the three finder corners must be (0,0) (0,size-7) (size-7,0).  A wrong
    # corner formula would shift the data placement (regression seen once on
    # the emulator: bottom-left finder was missing).
    check("int br = (f == 2) ? size - 7 : 0;" in src and
          "int bc = (f == 1) ? size - 7 : 0;" in src,
          "qr.c places finders at top-left/top-right/bottom-left")
    check("expectedFn" in src and "s_qrRemainder[version]" in src and
          "placed != totalCw * 8" in src,
          "qr.c verifies function-module count + placement count")

    if hashes:
        c_hashes = _parse_c_u32_array(src, "s_qrSelfTestHash")
        check(c_hashes is not None, "s_qrSelfTestHash exists in qr.c")
        if c_hashes is not None:
            check(c_hashes == hashes,
                  "qr.c self-test hashes match reference: C=%r py=%r" %
                  (["0x%08X" % h for h in c_hashes],
                   ["0x%08X" % h for h in hashes]))
        for text in QR_SELFTEST_CASES:
            # the long case is built in C from a prefix + fill loop; only the
            # short leading literal is required in the source
            probe = text[:16]
            check(probe in src, "qr.c contains self-test literal %r" % probe)


def test_qr_preview():
    """Render preview PNGs of the real URL QR (4-module quiet zone) for review."""
    try:
        from PIL import Image
    except Exception as exc:  # pragma: no cover
        check(False, "Pillow importable (%s)" % exc)
        return
    for text, filename in (
            ("http://192.168.1.116:8080/", "qr_preview.png"),
            ("http://192.168.1.112:8080/", "qr_preview_emulator_ip.png"),
            ("http://10.0.0.1:8080/", "qr_preview_lan.png")):
        qr = qr_encode(text)
        if not check(qr is not None, "preview QR encodes %r" % text):
            continue
        scale = 10
        quiet = 4
        n = qr.size + quiet * 2
        img = Image.new("RGB", (n * scale, n * scale), (255, 255, 255))
        px = img.load()
        for r in range(qr.size):
            for c in range(qr.size):
                if qr.modules[r][c]:
                    for dy in range(scale):
                        for dx in range(scale):
                            px[(quiet + c) * scale + dx,
                               (quiet + r) * scale + dy] = (0, 0, 0)
        os.makedirs(CACHE, exist_ok=True)
        path = os.path.join(CACHE, filename)
        img.save(path)
        print("  [ok] wrote %s (%dx%d, %d modules, v%d)" %
              (path, img.width, img.height, qr.size, (qr.size - 17) // 4))


def test_http_parsing():
    print("[HTTP] request parsing / path security / file name filtering ...")

    # ---- url decode ----
    check(http_url_decode(b"sdmc%3A%2Fbooks%2F%E4%BC%A0%E4%B9%A6%2Fa.epub")
          == b"sdmc:/books/\xe4\xbc\xa0\xe4\xb9\xa6/a.epub", "url decode utf-8")
    check(http_url_decode("a+b%20c") == b"a b c", "url decode + and %20")
    check(http_url_decode("%zz") == b"%zz", "url decode malformed kept")
    check(http_url_decode("%41") == b"A", "url decode simple")
    check(http_url_decode("") == b"", "url decode empty")

    # ---- url encode ----
    check(http_url_encode("sdmc:/books/传书/a b.epub".encode("utf-8")) ==
          "sdmc%3A/books/%E4%BC%A0%E4%B9%A6/a%20b.epub", "url encode")
    check(http_url_encode(b"sdmc:/a.txt") == "sdmc%3A/a.txt", "url encode safe chars")

    # ---- filename sanitize (operates on bytes, like the C helper) ----
    check(sanitize_filename(b"../../etc/passwd") == b"passwd",
          "filename traversal stripped")
    check(sanitize_filename(b"a/b/../c.epub") == b"c.epub", "filename basename")
    check(sanitize_filename(b"a\\b\\c.epub") == b"c.epub", "filename windows basename")
    check(sanitize_filename(b'bad:name*?"<>|.epub') == b"bad_name______.epub",
          "filename invalid chars replaced")
    check(sanitize_filename(b"..") == b"", "filename '..' rejected")
    check(sanitize_filename(b".") == b"", "filename '.' rejected")
    check(sanitize_filename(b"") == b"", "filename empty rejected")
    check(sanitize_filename("正常书名.epub") == "正常书名.epub".encode(), "filename utf-8 kept")
    check(sanitize_filename(b"x" * 300) == b"x" * 200, "filename capped at 200 bytes")
    check(sanitize_filename(b"/root/.hidden") == b"hidden", "filename dot-prefix stripped")
    check(sanitize_filename(b"  .a.epub ") == b"a.epub",
          "filename leading blanks+dots stripped")
    check(sanitize_filename(b"...") == b"", "filename only dots rejected")
    check(sanitize_filename(b"  .  ") == b"", "filename blanks+dots rejected")
    name201 = "书".encode() * 70          # 210 bytes, 70 complete sequences
    check(len(sanitize_filename(name201)) == 198, "utf-8 name truncated at sequence boundary")
    check(sanitize_filename(b"a\x01b\x7fc").replace(b"_", b"") == b"abc",
          "filename control chars replaced")

    # ---- download path allow-list ----
    check(path_allowed_for_download("sdmc:/books/a.epub"), "download allowed book")
    check(path_allowed_for_download("sdmc:/books/传书/a.epub"), "download allowed subdir")
    check(path_allowed_for_download("sdmc:/novels/a.txt"), "download allowed novels")
    check(path_allowed_for_download("sdmc:/3ds/Reader/books/a.epub"), "download allowed reader dir")
    check(not path_allowed_for_download("sdmc:/music/a.mp3"), "download denied music")
    check(not path_allowed_for_download("sdmc:/books/../music/a.mp3"), "download denied traversal")
    check(not path_allowed_for_download("sdmc:/books\\a.epub"), "download denied backslash")
    check(not path_allowed_for_download("/books/a.epub"), "download denied relative")
    check(not path_allowed_for_download("sdmc:/books_evil/a.epub"), "download denied prefix trick")
    check(not path_allowed_for_download("sdmc:/books"), "download denied root itself")
    check(not path_allowed_for_download(""), "download denied empty")
    check(not path_allowed_for_download(b"sdmc:/books/a\x00.epub"), "download denied NUL")

    # ---- content types ----
    check(content_type_for("a.epub") == "application/epub+zip", "ct epub")
    check(content_type_for("A.TXT") == "text/plain; charset=utf-8", "ct txt case")
    check(content_type_for("a.cbz") == "application/zip", "ct cbz")
    check(content_type_for("a.zip") == "application/zip", "ct zip")
    check(content_type_for("a.mp3") == "application/octet-stream", "ct other")

    # ---- request line ----
    check(parse_request_line("GET / HTTP/1.1") == ("GET", "/"), "request GET /")
    check(parse_request_line("PUT /upload?to=books&name=a.epub HTTP/1.1") ==
          ("PUT", "/upload?to=books&name=a.epub"), "request PUT")
    check(parse_request_line("GET / HTTP/1.0") == ("GET", "/"),
          "request HTTP/1.0 accepted")
    check(parse_request_line("GET  / HTTP/1.1") == (None, None), "request double space rejected")
    check(parse_request_line("GET / HTTP/2.0") == (None, None), "request HTTP/2.0 rejected")
    check(parse_request_line("GET / HTTP/1.1 ") == (None, None), "request trailing space rejected")
    check(parse_request_line("garbage") == (None, None), "request garbage rejected")
    check(parse_request_line("GET /") == (None, None), "request missing proto rejected")
    check(parse_request_line("GET / HTTP/1.1") == ("GET", "/"), "request HTTP/1.1")

    # ---- absolute-form target rewrite ----
    check(origin_form_target("http://192.168.1.116:8080/") == "/",
          "origin form root")
    check(origin_form_target("http://192.168.1.116:8080/status?x=1") == "/status?x=1",
          "origin form path+query")
    check(origin_form_target("/download?p=x") == "/download?p=x",
          "origin form keeps origin form")
    check(origin_form_target("https://h") == "", "origin form no slash")

    # ---- target split / query params ----
    check(split_target("/download?p=a%3Ab") == ("/download", "p=a%3Ab"), "target split")
    check(split_target("/") == ("/", None), "target split no query")
    check(query_param("to=books&name=x.epub", "to") == b"books", "query first")
    check(query_param("to=books&name=x.epub", "name") == b"x.epub", "query second")
    check(query_param("to=books", "name") is None, "query missing")
    check(query_param(None, "to") is None, "query none")
    check(query_param("to=books&to=music", "to") == b"books", "query duplicate first wins")

    # ---- content length ----
    check(parse_content_length("0") == (True, 0), "cl 0")
    check(parse_content_length("12345") == (True, 12345), "cl digits")
    check(parse_content_length("123456789012") == (True, 123456789012), "cl 12 digits")
    check(parse_content_length("") == (False, 0), "cl empty")
    check(parse_content_length("-1") == (False, 0), "cl negative")
    check(parse_content_length("12a") == (False, 0), "cl junk")
    check(parse_content_length("99999999999999") == (True, 99999999999999),
          "cl 14 digits ok")
    check(parse_content_length("9999999999999999999") == (False, 0),
          "cl overflow/too many digits rejected")
    check(parse_content_length(" 77 ") == (True, 77), "cl trimmed")
    check(parse_content_length("1 2") == (False, 0), "cl inner blank rejected")
    check(parse_content_length("\t42\t") == (True, 42), "cl tabs trimmed")
    check(parse_content_length("999999999999999") == (False, 0),
          "cl 15 digits over parser limit rejected")


def test_http_responses():
    print("[HTTP] response formatting ...")
    body = b"hello"
    raw = http_response(200, "text/plain; charset=utf-8", body)
    st, hd, bd = validate_response(raw, 200, body)
    check(hd.get("content-type") == "text/plain; charset=utf-8", "response content-type")
    check(hd.get("connection") == "close", "response Connection: close")
    check(hd.get("cache-control") == "no-store", "response no-store")

    raw = http_response(404, "text/plain; charset=utf-8", b"not found")
    validate_response(raw, 404, b"not found")

    raw = http_response(200, "text/html; charset=utf-8", b"<html></html>")
    st, hd, bd = validate_response(raw, 200, b"<html></html>")
    check(hd.get("content-type") == "text/html; charset=utf-8", "html content-type")

    # status endpoint contract: "<token> files=N recv=M req=R ip=x.x.x.x"
    for status_text in ("ready files=3 recv=2 req=17 ip=192.168.1.116",
                        "connecting files=0 recv=0 req=0 ip=0.0.0.0",
                        "error files=0 recv=0 req=0 ip=0.0.0.0"):
        raw = http_response(200, "text/plain; charset=utf-8",
                            status_text.encode())
        st, hd, bd = validate_response(raw, 200, status_text.encode())
        m = re.match(rb"^(ready|error|connecting) files=(\d+) recv=(\d+)"
                     rb" req=(\d+) ip=(\d+\.\d+\.\d+\.\d+)$", bd)
        check(m is not None, "status body matches contract: %r" % bd)


# =============================================================================
# 4. full request mirror: header parsing + dispatch (same decisions as C)
# =============================================================================

def parse_headers(lines):
    """Mirror of parseHeaders(): returns {hasCL, cl, chunked}."""
    h = {"hasCL": False, "cl": 0, "chunked": False}
    for line in lines:
        if ":" not in line:
            continue
        name, value = line.split(":", 1)
        name = name.rstrip(" \t")
        lname = name.lower()
        if lname == "content-length":
            ok, v = parse_content_length(value)
            if ok:
                h["hasCL"] = True
                h["cl"] = v
        elif lname == "transfer-encoding":
            if "chunked" in value.lower():
                h["chunked"] = True
    return h


def http_dispatch(method, target, headers):
    """Mirror of dispatchRequest() / handle*() routing and validation order.

    Returns a dict; route is one of index/status/download/upload/nocontent/error.
    """
    target = origin_form_target(target)
    path, query = split_target(target)
    if method == "GET":
        if path == "/":
            return {"route": "index"}
        if path == "/status":
            return {"route": "status"}
        if path == "/download":
            p = query_param(query, "p")
            if p is None:
                return {"route": "error", "code": 400}
            if b"\x00" in p:
                return {"route": "error", "code": 400}
            if len(p) > 400 - 1:
                return {"route": "error", "code": 414}
            if not path_allowed_for_download(p):
                return {"route": "error", "code": 403}
            return {"route": "download", "path": p}
        if path == "/favicon.ico":
            return {"route": "nocontent"}
        return {"route": "error", "code": 404}
    if method == "PUT":
        if path == "/upload":
            name = query_param(query, "name")
            if name is None or len(name) == 0 or len(name) >= 808:
                return {"route": "error", "code": 400}
            safe = sanitize_filename(name)
            if not safe:
                return {"route": "error", "code": 400}
            if not headers["hasCL"] or headers["chunked"]:
                return {"route": "error", "code": 411}
            if headers["cl"] > MAX_UPLOAD_BYTES:
                return {"route": "error", "code": 413}
            to = query_param(query, "to")
            music = (to is not None and to.lower() == b"music")
            return {"route": "upload", "name": safe,
                    "to": "music" if music else "books", "cl": headers["cl"]}
        return {"route": "error", "code": 404}
    if method == "HEAD":
        return {"route": "nocontent"}
    return {"route": "error", "code": 405}


def parse_http_request_mirror(raw):
    """Mirror of headerPump() + parseRequestLine() + parseHeaders().

    Returns dict with method/target/headers/body or {'error': code}.
    """
    sep = raw.find(b"\r\n\r\n")
    if sep < 0:
        return {"error": 431 if len(raw) >= 4096 else None,
                "incomplete": True}
    head = raw[:sep].split(b"\r\n")
    try:
        line0 = head[0].decode("latin-1")
    except Exception:
        return {"error": 400}
    if len(head[0]) >= 900:
        return {"error": 400}
    method, target = parse_request_line(line0)
    if method is None:
        return {"error": 400}
    if len(method) >= 8 or len(target) >= 520:
        return {"error": 400}
    headers = parse_headers([ln.decode("latin-1") for ln in head[1:]])
    return {"method": method, "target": target, "headers": headers,
            "body": raw[sep + 4:]}


# =============================================================================
# 5. embedded HTML page validation (extracted from source/wifi_transfer.c)
# =============================================================================

def _read_text(path):
    try:
        return open(path, "r", encoding="utf-8").read()
    except OSError:
        return None


def extract_c_string_concat(src, varname):
    """Join the C string literal concatenation assigned to `varname`."""
    m = re.search(r"static\s+const\s+char\s*\*\s*const\s+" + re.escape(varname) +
                  r"\s*=\s*", src)
    if not m:
        return None
    i = m.end()
    out = []
    n = len(src)
    escapes = {"n": "\n", "t": "\t", "r": "\r", '"': '"', "\\": "\\",
               "0": "\0", "'": "'"}
    while i < n:
        ch = src[i]
        if ch == '"':
            i += 1
            while i < n and src[i] != '"':
                if src[i] == "\\" and i + 1 < n:
                    e = src[i + 1]
                    out.append(escapes.get(e, e))
                    i += 2
                else:
                    out.append(src[i])
                    i += 1
            i += 1                       # closing quote
            continue
        if ch in " \t\r\n":
            i += 1
            continue
        if ch == ";":
            break
        i += 1
    return "".join(out)


def html_escape_mirror(s):
    out = []
    for ch in s:
        if ch == "&":
            out.append("&amp;")
        elif ch == "<":
            out.append("&lt;")
        elif ch == ">":
            out.append("&gt;")
        elif ch == '"':
            out.append("&quot;")
        elif ch == "'":
            out.append("&#39;")
        else:
            out.append(ch)
    return "".join(out)


def html_book_item_mirror(name, path, size_str):
    """Mirror of appendBookItem() in wifi_transfer.c."""
    return ('<li><a href="/download?p=' +
            http_url_encode(path.encode("utf-8")) +
            '"><span class="n">' + html_escape_mirror(name) +
            '</span><span class="s">' + size_str + '</span></a></li>\n')


def build_index_page_mirror(head, foot, items, files_count):
    """Mirror of buildIndexPage() in wifi_transfer.c."""
    page = head
    if files_count == 0:
        page += '<li class="empty">SD 卡上还没有书籍，先上传一本吧。</li>\n'
    page += "".join(items)
    page += "</ul>\n<p class=\"note\">"
    page += "共 %d 个可下载文件" % files_count
    page += " · 目录：/books、/novels、/小说、/3ds/Reader/books</p>\n"
    page += foot
    return page


class _TagBalance(HTMLParser):
    """Small structural validator for the generated page."""

    VOID = {"meta", "input", "br", "hr", "img", "link", "source", "area"}

    def __init__(self):
        HTMLParser.__init__(self, convert_charrefs=False)
        self.stack = []
        self.errors = []

    def handle_starttag(self, tag, attrs):
        if tag not in self.VOID:
            self.stack.append(tag)

    def handle_startendtag(self, tag, attrs):
        pass

    def handle_endtag(self, tag):
        if tag in self.VOID:
            return
        if not self.stack:
            self.errors.append("unexpected </%s>" % tag)
            return
        if self.stack[-1] != tag:
            self.errors.append("mismatch </%s>, open <%s>" %
                               (tag, self.stack[-1]))
            return
        self.stack.pop()


def test_html_page():
    print("[HTML] validating embedded mobile page from source/wifi_transfer.c ...")
    src = _read_text(WIFI_C_PATH)
    if not check(src is not None, "source/wifi_transfer.c readable"):
        return
    head = extract_c_string_concat(src, "s_htmlHead")
    foot = extract_c_string_concat(src, "s_htmlFoot")
    if not check(head is not None and foot is not None,
                 "s_htmlHead/s_htmlFoot string literals found"):
        return
    check(head.startswith("<!DOCTYPE html>"), "page starts with doctype")
    check("viewport" in head and "charset=\"utf-8\"" in head,
          "mobile viewport + utf-8 meta")
    check("id=\"f\" type=\"file\" multiple" in head,
          "multi-file upload input present")
    check("id=\"to\"" in head and "value=\"books\"" in head and
          "value=\"music\"" in head, "upload target selector books/music")
    check("id=\"log\"" in head, "upload progress log container")
    check("id=\"list\"" in head, "download list container")
    check("<link rel=\"icon\" href=\"data:,\">" in head,
          "inline favicon prevents a browser favicon request")
    check("/books/传书/" in head, "page mentions /books/传书/")
    check("/music/" in head, "page mentions /music/")
    check("200 MB" in head, "page mentions 200 MB limit")
    check("XMLHttpRequest" in foot, "upload uses XMLHttpRequest")
    check("xhr.open('PUT'" in foot, "upload uses PUT")
    check("encodeURIComponent(file.name)" in foot, "upload name url-encoded")
    check("'/upload?to='" in foot, "upload endpoint used")
    check("location.href='/'" in foot, "page refreshes list after upload")
    check("/books/传书/" in foot and "/music/" in foot, "footer target dirs")

    # assemble a page with representative books and validate its structure
    items = [
        html_book_item_mirror("三体（全集）.epub", "sdmc:/books/三体（全集）.epub", "3.2 MB"),
        html_book_item_mirror("a & b <test>.txt", "sdmc:/novels/a & b <test>.txt", "12 KB"),
        html_book_item_mirror("漫画.cbz", "sdmc:/books/传书/漫画.cbz", "48.0 MB"),
        html_book_item_mirror("x" * 60 + ".zip", "sdmc:/books/传书/" + "x" * 60 + ".zip", "1.0 KB"),
    ]
    page = build_index_page_mirror(head, foot, items, len(items))
    check("&amp;" in page and "&lt;test&gt;" in page,
          "file names are HTML-escaped")
    check('/download?p=sdmc%3A/books/' in page,
          "download link uses absolute url-encoded path")
    check("三体" in page, "UTF-8 Chinese file names preserved")
    parser = _TagBalance()
    parser.feed(page)
    parser.close()
    check(not parser.errors, "page tags balanced: %r" % parser.errors[:3])
    check(not parser.stack, "no unclosed tags at end: %r" % parser.stack[:5])

    empty_page = build_index_page_mirror(head, foot, [], 0)
    check("还没有书籍" in empty_page, "empty state message present")
    parser = _TagBalance()
    parser.feed(empty_page)
    parser.close()
    check(not parser.errors and not parser.stack, "empty page well formed")

    # 200 typical books must fit inside the C buffer (WIFI_HTML_SIZE)
    mws = re.search(r"#define\s+WIFI_HTML_SIZE\s+\((\d+)\s*\*\s*(\d+)\)", src)
    html_size = int(mws.group(1)) * int(mws.group(2)) if mws else 64 * 1024
    check(html_size >= 48 * 1024, "HTML buffer is at least 48 KiB")
    typ = []
    for i in range(200):
        name = "轻小说标题比较长的一本测试书 %03d.epub" % i
        typ.append(html_book_item_mirror(
            name, "sdmc:/books/传书/" + name, "12.3 MB"))
    page200 = build_index_page_mirror(head, foot, typ, 200)
    check(len(page200.encode("utf-8")) < html_size,
          "200 typical book items fit in the %d-byte HTML buffer (page=%d)" %
          (html_size, len(page200.encode("utf-8"))))


# =============================================================================
# 6. C source conformance scan for source/wifi_transfer.c
# =============================================================================

def test_wifi_c_conformance():
    print("[C] source conformance scan (wifi_transfer.c / wifi_transfer.h) ...")
    src = _read_text(WIFI_C_PATH)
    hdr = _read_text(os.path.join(PROJECT, "include", "wifi_transfer.h"))
    if not check(src is not None, "wifi_transfer.c readable"):
        return
    if not check(hdr is not None, "wifi_transfer.h readable"):
        return

    # header: exact plan §3.3 API
    for decl in [
        "void wifiTransferInit(void);",
        "void wifiTransferExit(void);",
        "void wifiTransferEnter(void);",
        "void wifiTransferLeave(void);",
        "void wifiTransferUpdate(u32 down, u32 held, const touchPosition *touch);",
        "void wifiTransferDrawTop(void);",
        "void wifiTransferDrawBottom(void);",
        "bool wifiTransferWantsExit(void);",
        "const char *wifiTransferStatusToken(void);",
        "const char *wifiTransferUrl(void);",
        "int  wifiTransferReceivedCount(void);",
    ]:
        check(decl in hdr, "header declares: %s" % decl)

    # required runtime pieces
    checks = [
        ("port 8080", "#define WIFI_PORT" in src and "8080" in src),
        ("1MB aligned soc buffer",
         "memalign(0x1000, WIFI_SOC_BUF_SIZE)" in src and
         "0x100000" in src),
        ("multi-client slot array",
         re.search(r"#define\s+WIFI_MAX_CLIENTS\s+4\b", src) is not None and
         "s_clients[WIFI_MAX_CLIENTS]" in src),
        ("accept drains pending + evicts idle",
         "WIFI_MAX_ACCEPTS" in src and "clientEvictIdle" in src and
         "clientFreeSlot" in src),
        ("200MB upload cap", "200ull * 1024ull * 1024ull" in src),
        ("GET / route", '!strcmp(path, "/")' in src),
        ("GET /status route", '!strcmp(path, "/status")' in src),
        ("GET /download route", '!strcmp(path, "/download")' in src),
        ("GET /favicon.ico -> 204", '"/favicon.ico"' in src and
         "sendNoContent" in src and
         '"HTTP/1.1 204 No Content\\r\\n"' in src),
        ("PUT /upload route", '!strcmp(path, "/upload")' in src),
        ("HTTP/1.0 accepted", 'strcmp(proto, "HTTP/1.0")' in src),
        ("absolute-form target rewrite", "originFormTarget" in src),
        ("405 for other methods", "method not allowed" in src),
        ("Content-Length required (411)", "Content-Length required" in src),
        ("413 too large", "file larger than 200 MB" in src),
        ("download 403", "forbidden" in src),
        ("Connection: close",
         '"Connection: close\\r\\n"' in src),
        ("Cache-Control: no-store", '"Cache-Control: no-store\\r\\n"' in src),
        ("filename* RFC5987", "filename*=UTF-8''" in src),
        ("book dirs scanned", '"sdmc:/books"' in src and
         '"sdmc:/novels"' in src and '"小说"' not in src and
         "小说" in src and
         '"sdmc:/3ds/Reader/books"' in src),
        ("upload dir 传书", '"sdmc:/books/传书"' in src),
        ("music dir", '"sdmc:/music"' in src),
        ("upload part file", ".part" in src and "rename(" in src),
        ("upload log format", 'wifi: recv name=%s size=%llu to=%s' in src),
        ("qr selftest log", 'wifi: qr selftest %s %s' in src),
        ("enter log", 'wifi: enter ip=%s url=%s' in src),
        ("error log", 'wifi: enter state=error reason=%s' in src),
        ("leave log", 'wifi: leave recv=%d' in src),
        ("status body includes req",
         '"%s files=%d recv=%d req=%d ip=%s"' in src),
        ("diag log req", 'wifi: req %s %.80s hdr=%d slot=%d' in src),
        ("diag log resp", 'wifi: resp %d bytes=%d slot=%d' in src),
        ("diag log resp html",
         'wifi: resp 200 bytes=%d slot=%d ctype=html' in src),
        ("diag log conn open", 'wifi: conn open %s:%u slot=%d' in src),
        ("diag log conn close",
         'wifi: conn close %s:%u slot=%d reason=%s' in src),
        ("diag log recv err", 'wifi: recv err slot=%d errno=%d' in src),
        ("idle timeout 5s",
         re.search(r"#define\s+WIFI_IDLE_TIMEOUT_MS\s+5000\b", src) is not None),
        ("upload timeout 20s",
         re.search(r"#define\s+WIFI_UPLOAD_TIMEOUT_MS\s+20000\b", src) is not None),
        ("tx timeout 30s",
         re.search(r"#define\s+WIFI_TX_TIMEOUT_MS\s+30000\b", src) is not None),
        ("on-screen request counter",
         "s_reqCount" in src and "请求 %d · 接收 %d · 连接 %d" in src),
        ("on-screen failure reason",
         "s_lastFail" in src and "最近: %s" in src),
        ("qrDraw used", "qrDraw(&s_qr" in src),
        ("programmatic UI", src.count("rdRect(") >= 10 and
         src.count("textDraw") >= 20 and "rdImage" not in src),
        ("no malloc", re.search(r"\bmalloc\s*\(", src) is None),
        ("no raster assets", ".t3x" not in src and
         "C2D_SpriteSheetLoad" not in src),
        ("no static C2D_Color32",
         re.search(r"static\s+const\s+[^;=]+\s*=\s*C2D_Color32\s*\(", src)
         is None),
        ("no blocking MSG_WAITALL", "MSG_WAITALL" not in src),
        ("touch return button", "KEY_TOUCH" in src and "WIFI_BTN_W" in src),
        ("B returns", "KEY_B" in src and "s_wantsExit" in src),
    ]
    for what, ok in checks:
        check(ok, "C: " + what)

    # non-blocking socket setup present for listen + client
    check("O_NONBLOCK" in src and src.count("setNonBlock(") >= 3,
          "C: O_NONBLOCK set on listen + client sockets")
    # per-frame I/O budgets
    check("WIFI_RECV_BUDGET" in src and "WIFI_SEND_BUDGET" in src,
          "C: per-frame I/O budgets")
    # status token strings are exactly the contract tokens
    for tok in ("off", "connecting", "ready", "error"):
        check('"%s"' % tok in src, "C: status token %r" % tok)

    # SOC lifecycle: initialized once (ensureSoc, called from Enter), kept
    # across Leave, released only in wifiTransferExit (appExit).
    def func_body(name):
        m = re.search(r"\b" + re.escape(name) + r"\s*\([^)]*\)\s*\{", src)
        if not m:
            return None
        start = m.end() - 1
        depth = 0
        for i in range(start, len(src)):
            if src[i] == "{":
                depth += 1
            elif src[i] == "}":
                depth -= 1
                if depth == 0:
                    return src[start:i + 1]
        return None

    body_leave = func_body("wifiTransferLeave")
    body_exit = func_body("wifiTransferExit")
    body_enter = func_body("wifiTransferEnter")
    check(body_enter is not None and "ensureSoc()" in body_enter,
          "C: Enter uses ensureSoc (init once, retry on failure)")
    check(body_leave is not None and "socExit" not in body_leave and
          "free(s_socMem)" not in body_leave and
          "closeListen()" in body_leave,
          "C: Leave only closes listener/clients (SOC session kept)")
    check(body_exit is not None and "socExit()" in body_exit and
          "free(s_socMem)" in body_exit,
          "C: Exit releases SOC session + buffer")
    check(src.count("socInit(s_socMem") == 1,
          "C: socInit called from exactly one place")
    check(src.count("socExit()") == 1, "C: socExit called from exactly one place")


def test_http_requests():
    print("[HTTP] full request mirror: browser-shaped requests -> dispatch ...")

    # --- realistic GET / (mobile Chrome) ---
    raw = (b"GET / HTTP/1.1\r\n"
           b"Host: 192.168.1.116:8080\r\n"
           b"User-Agent: Mozilla/5.0 (iPhone; CPU iPhone OS 17_0 like Mac OS X)\r\n"
           b"Accept: text/html,application/xhtml+xml\r\n"
           b"Connection: keep-alive\r\n\r\n")
    req = parse_http_request_mirror(raw)
    check(req.get("method") == "GET" and req.get("target") == "/",
          "parse browser GET /")
    check(http_dispatch("GET", "/", req["headers"])["route"] == "index",
          "dispatch GET / -> index")

    # --- GET /status (QA auto test) ---
    req = parse_http_request_mirror(b"GET /status HTTP/1.1\r\nHost: x\r\n\r\n")
    d = http_dispatch(req["method"], req["target"], req["headers"])
    check(d["route"] == "status", "dispatch GET /status -> status")

    # --- GET /download with URL-encoded absolute path ---
    target = "/download?p=" + http_url_encode(
        "sdmc:/books/传书/三体.epub".encode("utf-8"))
    req = parse_http_request_mirror(
        ("GET " + target + " HTTP/1.1\r\nHost: x\r\n\r\n").encode())
    d = http_dispatch(req["method"], req["target"], req["headers"])
    check(d["route"] == "download" and
          d["path"] == "sdmc:/books/传书/三体.epub".encode("utf-8"),
          "dispatch GET /download decodes UTF-8 path")

    # --- download security cases ---
    for p, expect in [
        ("sdmc:/music/a.mp3", 403),
        ("sdmc:/books/../music/a.mp3", 403),
        ("sdmc:/books\\a.epub", 403),
        ("/books/a.epub", 403),
        ("sdmc:/books_evil/a.epub", 403),
        ("sdmc:/books", 403),
        ("sdmc:/books/a%00.epub", 400),
    ]:
        target = "/download?p=" + p
        d = http_dispatch("GET", target, {"hasCL": False, "cl": 0,
                                          "chunked": False})
        check(d["route"] == "error" and d["code"] == expect,
              "download %r -> %d (got %r)" % (p, expect, d))
    d = http_dispatch("GET", "/download", {"hasCL": False, "cl": 0,
                                           "chunked": False})
    check(d["route"] == "error" and d["code"] == 400,
          "download without p -> 400")

    # --- realistic PUT /upload (XHR file body) ---
    body = b"x" * 1234
    raw = (b"PUT /upload?to=books&name=" +
           http_url_encode("三体.epub".encode()).encode("ascii") +
           b" HTTP/1.1\r\n"
           b"Host: 192.168.1.116:8080\r\n"
           b"Content-Type: application/epub+zip\r\n"
           b"Content-Length: 1234\r\n"
           b"Origin: http://192.168.1.116:8080\r\n\r\n" + body)
    req = parse_http_request_mirror(raw)
    check(req["headers"]["hasCL"] and req["headers"]["cl"] == 1234,
          "parse Content-Length 1234")
    check(req["body"] == body, "body bytes follow the header")
    d = http_dispatch(req["method"], req["target"], req["headers"])
    check(d["route"] == "upload" and d["to"] == "books" and
          d["name"] == "三体.epub".encode() and d["cl"] == 1234,
          "dispatch PUT /upload books name decoded+sanitized: %r" % (d,))

    # --- upload target music + tricky names ---
    for name, want in [
        ("%E4%BC%A0.mp3", "传.mp3".encode()),
        ("../../evil.epub", b"evil.epub"),
        ("..%2F..%2Fevil.epub", b"evil.epub"),
        ("bad:name*?.epub", b"bad_name__.epub"),
        ("%2E%2E", None),
        ("", None),
    ]:
        raw = ("PUT /upload?to=music&name=" + name +
               " HTTP/1.1\r\nContent-Length: 0\r\n\r\n").encode()
        req = parse_http_request_mirror(raw)
        d = http_dispatch(req["method"], req["target"], req["headers"])
        if want is None:
            check(d["route"] == "error" and d["code"] == 400,
                  "upload bad name %r -> 400 (got %r)" % (name, d))
        else:
            check(d["route"] == "upload" and d["name"] == want,
                  "upload name %r -> %r (got %r)" % (name, want, d))
    check(http_dispatch("PUT", "/upload?to=music&name=a.mp3",
                        {"hasCL": True, "cl": 10, "chunked": False})["to"] ==
          "music", "to=music selects music dir")
    check(http_dispatch("PUT", "/upload?name=a.mp3",
                        {"hasCL": True, "cl": 10, "chunked": False})["to"] ==
          "books", "missing to defaults to books")

    # --- upload error cases (order matters) ---
    cases = [
        (b"PUT /upload?to=books&name=a.epub HTTP/1.1\r\nHost: x\r\n\r\n",
         411, "missing Content-Length"),
        (b"PUT /upload?to=books&name=a.epub HTTP/1.1\r\n"
         b"Transfer-Encoding: chunked\r\n\r\n", 411, "chunked"),
        (b"PUT /upload?to=books&name=a.epub HTTP/1.1\r\n"
         b"Content-Length: 209715201\r\n\r\n", 413, "over 200MB"),
        (b"PUT /upload?to=books&name=a.epub HTTP/1.1\r\n"
         b"Content-Length: 209715200\r\n\r\n", None, "exactly 200MB ok"),
        (b"PUT /upload?to=books&name=a.epub HTTP/1.1\r\n"
         b"Content-Length: 1 2\r\n\r\n", 411, "inner space rejected"),
        (b"PUT /upload?to=books&name=a.epub HTTP/1.1\r\n"
         b"Content-Length:   42   \r\n\r\n", None, "padded CL ok"),
        (b"DELETE / HTTP/1.1\r\nHost: x\r\n\r\n", 405, "bad method"),
        (b"GET /nope HTTP/1.1\r\nHost: x\r\n\r\n", 404, "unknown route"),
    ]
    for raw, want_code, what in cases:
        req = parse_http_request_mirror(raw)
        if "error" in req and want_code is None:
            check(False, "request mirror error for %s: %r" % (what, req))
            continue
        if req.get("error") == 400:
            got = 400
        elif want_code in (411, 413):
            got = http_dispatch(req["method"], req["target"],
                                req["headers"])
            got = got.get("code")
        else:
            d = http_dispatch(req["method"], req["target"],
                              req["headers"])
            got = d.get("code")
        if want_code is None:
            check(got is None, "%s accepted (got %r)" % (what, got))
        else:
            check(got == want_code, "%s -> %d (got %r)" %
                  (what, want_code, got))

    # --- v1.7.1 robustness: HTTP/1.0, absolute-form target, favicon, HEAD ---
    req = parse_http_request_mirror(
        b"GET / HTTP/1.0\r\nHost: 192.168.1.116:8080\r\n\r\n")
    check(req.get("method") == "GET" and req.get("target") == "/",
          "HTTP/1.0 request parsed")
    check(http_dispatch(req["method"], req["target"],
                        req["headers"])["route"] == "index",
          "HTTP/1.0 GET / -> index")
    req = parse_http_request_mirror(
        b"GET http://192.168.1.116:8080/status HTTP/1.1\r\nHost: x\r\n\r\n")
    d = http_dispatch(req["method"], req["target"], req["headers"])
    check(d["route"] == "status", "absolute-form target -> origin form")
    req = parse_http_request_mirror(
        b"GET /favicon.ico HTTP/1.1\r\nHost: x\r\nUser-Agent: Safari\r\n\r\n")
    d = http_dispatch(req["method"], req["target"], req["headers"])
    check(d["route"] == "nocontent", "favicon -> 204")
    req = parse_http_request_mirror(
        b"HEAD / HTTP/1.1\r\nHost: x\r\n\r\n")
    d = http_dispatch(req["method"], req["target"], req["headers"])
    check(d["route"] == "nocontent", "HEAD -> 204")
    # keep-alive request is still answered with Connection: close
    raw_resp = http_response(200, "text/html; charset=utf-8", b"<html></html>")
    st, hd, bd = validate_response(raw_resp, 200, b"<html></html>")
    check(hd.get("connection") == "close", "keep-alive request -> close reply")

    # --- malformed request lines are rejected ---
    for raw in (b"GET  / HTTP/1.1\r\n\r\n",
                b"GET / HTTP/2.0\r\n\r\n",
                b"garbage\r\n\r\n",
                b"GET /\r\n\r\n"):
        req = parse_http_request_mirror(raw)
        check(req.get("error") == 400, "malformed request rejected: %r" %
              raw.split(b"\r\n")[0])

    # --- incomplete header stays pending in C (no response yet) ---
    req = parse_http_request_mirror(b"GET / HTTP/1.1\r\nHost: x\r\n")
    check(req.get("incomplete") is True, "incomplete header waits for more data")

    # --- upload leftover handling: body bytes arriving with the header ---
    body = b"A" * 100
    raw = (b"PUT /upload?to=books&name=b.txt HTTP/1.1\r\n"
           b"Content-Length: 100\r\n\r\n" + body)
    req = parse_http_request_mirror(raw)
    check(req["body"] == body and len(req["body"]) == req["headers"]["cl"],
          "upload body can share the packet with headers")


# =============================================================================
# 7. optional live end-to-end test against a running 3DS / emulator server
# =============================================================================

def _http(url, method="GET", data=None, timeout=20):
    """One HTTP request (Connection: close).  Returns (status, headers, body)."""
    import urllib.request
    import urllib.error
    req = urllib.request.Request(url, data=data, method=method,
                                 headers={"Connection": "close"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return r.status, dict(r.headers), r.read()
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers), e.read()


def test_live(base_url):
    """End-to-end test against a real BookShelf 3DS WiFi server.

    Usage: python wifi_transfer_test.py --live http://192.168.1.116:8080
    (the 3DS must be on the WiFi transfer screen; a small test file is uploaded
    to sdmc:/books/传书/ and left there)."""
    base = base_url.rstrip("/")
    print("[LIVE] %s" % base)
    try:
        st, hd, body = _http(base + "/status")
    except Exception as exc:
        check(False, "live: /status reachable (%s)" % exc)
        return
    check(st == 200, "live: /status 200 (got %s)" % st)
    m = re.match(rb"^(ready|connecting|error) files=(\d+) recv=(\d+)"
                 rb" req=(\d+) ip=(\d+\.\d+\.\d+\.\d+)$", body)
    check(m is not None, "live: status format %r" % body)
    if not m:
        return
    token = m.group(1).decode()
    files = int(m.group(2))
    recv = int(m.group(3))
    reqs = int(m.group(4))
    print("  token=%s files=%d recv=%d req=%d" % (token, files, recv, reqs))
    if token != "ready":
        print("  (server not ready - UI/degraded path only, skipping HTTP tests)")
        return

    # ---- multi-connection scenario (the real-device white-screen fix) ----
    # Open an idle "preconnect" socket first, then load the page on a second
    # connection: the server must still answer promptly now (4 client slots).
    import socket as _socket
    import time as _time
    import urllib.parse
    u = urllib.parse.urlsplit(base)
    host = u.hostname
    port = u.port or 8080
    pre = _socket.create_connection((host, port), timeout=5)
    t0 = _time.time()
    st, hd, body = _http(base + "/")
    elapsed = _time.time() - t0
    check(st == 200, "live: page served while idle preconnect is open (%s)" % st)
    check(elapsed < 8.0,
          "live: page response not delayed by idle preconnect (%.2fs)" % elapsed)
    pre.close()
    import http.client
    fast = http.client.HTTPConnection(host, port, timeout=10)
    fast.request("GET", "/favicon.ico")
    resp = fast.getresponse()
    check(resp.status == 204, "live: favicon -> 204 (got %d)" % resp.status)
    resp.read()
    fast.close()

    # ---- index page ----
    st, hd, body = _http(base + "/")
    check(st == 200, "live: GET / 200 (got %s)" % st)
    check("text/html" in hd.get("Content-Type", ""), "live: / is HTML")
    check(b'id="f"' in body and b'id="list"' in body,
          "live: / has upload input + download list")
    check(b"/upload?to=" in body, "live: / references upload endpoint")
    check(b"Connection" not in body, "live: / body is not a header dump")

    # ---- upload a small text file ----
    stamp = "%d" % int(__import__("time").time())
    name = "wifi_live_test_%s.txt" % stamp
    payload = ("BookShelf 3DS WiFi upload test %s\n" % stamp).encode() * 200
    import urllib.parse
    q = urllib.parse.urlencode({"to": "books", "name": name})
    st, hd, body = _http(base + "/upload?" + q, method="PUT", data=payload)
    check(st == 200 and body.startswith(b"ok"),
          "live: PUT /upload -> 200 ok (got %s %r)" % (st, body[:40]))

    # ---- status counters moved ----
    st, hd, body = _http(base + "/status")
    m2 = re.match(rb"^(ready) files=(\d+) recv=(\d+) req=(\d+)"
                  rb" ip=(\d+\.\d+\.\d+\.\d+)$", body)
    check(m2 is not None and m2.group(3) == str(recv + 1).encode(),
          "live: recv counter incremented (%r)" % body)
    check(m2 is not None and int(m2.group(4)) > reqs,
          "live: req counter incremented (%r)" % body)

    # ---- download it back ----
    dl_path = "sdmc:/books/传书/" + name
    dl_url = base + "/download?p=" + urllib.parse.quote(dl_path, safe="/")
    st, hd, body = _http(dl_url)
    check(st == 200 and body == payload,
          "live: GET /download returns the uploaded bytes (%d bytes)" % len(body))
    check("attachment" in hd.get("Content-Disposition", ""),
          "live: download has Content-Disposition attachment")

    # ---- security guards ----
    for p, want in (("sdmc:/music/x.mp3", 403),
                    ("sdmc:/books/../music/a.mp3", 403),
                    ("sdmc:/books_evil/a.epub", 403),
                    ("sdmc:/books/no_such_file_%s.epub" % stamp, 404)):
        url = base + "/download?p=" + urllib.parse.quote(p, safe="/")
        st, hd, body = _http(url)
        check(st == want, "live: download %r -> %d (got %s)" % (p, want, st))

    # ---- 413 for an oversize declared upload (no body sent) ----
    try:
        import http.client
        u = urllib.parse.urlsplit(base)
        conn = http.client.HTTPConnection(u.hostname, u.port or 8080, timeout=10)
        conn.putrequest("PUT", "/upload?to=books&name=huge.bin")
        conn.putheader("Content-Length", str(200 * 1024 * 1024 + 1))
        conn.endheaders()
        resp = conn.getresponse()
        check(resp.status == 413, "live: oversize upload -> 413 (got %d)" %
              resp.status)
        conn.close()
    except Exception as exc:
        check(False, "live: oversize upload test (%s)" % exc)

    st, hd, body = _http(base + "/favicon.ico")
    check(st == 204, "live: /favicon.ico -> 204 (got %s)" % st)
    print("  (a %d-byte test file was left at %s on the SD card)" %
          (len(payload), dl_path))


# =============================================================================
# main
# =============================================================================

def main():
    live_url = None
    if "--live" in sys.argv:
        i = sys.argv.index("--live")
        if i + 1 < len(sys.argv):
            live_url = sys.argv[i + 1]
        else:
            print("usage: wifi_transfer_test.py [--live http://<3ds-ip>:8080]")
            return 2
    print("=" * 74)
    print("BookShelf 3DS v1.7 - WiFi transfer host self test")
    print("=" * 74)
    hashes = test_qr_self_test_hashes()
    test_qr_against_qrcode_lib()
    test_qr_c_tables(hashes)
    test_qr_preview()
    test_http_parsing()
    test_http_responses()
    test_http_requests()
    test_html_page()
    test_wifi_c_conformance()
    if live_url:
        test_live(live_url)

    print("-" * 74)
    if FAILS:
        print("FAILED: %d/%d checks" % (len(FAILS), CHECKS))
        for f in FAILS:
            print("  - " + f)
        return 1
    print("PASSED: %d checks" % CHECKS)
    return 0


if __name__ == "__main__":
    sys.exit(main())
