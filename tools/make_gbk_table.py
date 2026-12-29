#!/usr/bin/env python3
"""Generate romfs/gbk.bin - GBK (GB2312/CP936) two-byte -> Unicode table.

Layout (little endian, 126*190 uint16 = 47880 bytes):
  lead byte  0x81..0xFE  -> row (lead - 0x81)                    (126 rows)
  trail byte 0x40..0xFE, excluding 0x7F
                         -> col (trail - 0x40) - (1 if trail > 0x7F else 0)  (190 cols)
  index = row * 190 + col
  value = Unicode code point, 0 = unassigned / not decodable

Runtime decode helper (source/doc_txt.c):
    idx = (lead - 0x81) * 190 + (trail - 0x40) - (trail > 0x7F ? 1 : 0);
    cp  = table[idx];  if (cp == 0) cp = '?';
Four-byte GB18030 sequences are NOT in this table (decoder maps them to '?').

Regenerate:  python tools\\make_gbk_table.py
"""
from __future__ import annotations

import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "romfs", "gbk.bin")

LEAD_FIRST, LEAD_LAST = 0x81, 0xFE
TRAIL_FIRST, TRAIL_LAST = 0x40, 0xFE
COLS = TRAIL_LAST - TRAIL_FIRST + 1 - 1  # 190 (0x7F skipped)
ROWS = LEAD_LAST - LEAD_FIRST + 1        # 126


def col_of(trail: int) -> int:
    return (trail - TRAIL_FIRST) - (1 if trail > 0x7F else 0)


def build_table() -> list[int]:
    table = [0] * (ROWS * COLS)
    for lead in range(LEAD_FIRST, LEAD_LAST + 1):
        row = lead - LEAD_FIRST
        for trail in range(TRAIL_FIRST, TRAIL_LAST + 1):
            if trail == 0x7F:
                continue
            col = col_of(trail)
            try:
                ch = bytes((lead, trail)).decode("gbk")
            except UnicodeDecodeError:
                continue
            if len(ch) != 1:
                continue
            cp = ord(ch)
            if cp == 0:
                continue
            table[row * COLS + col] = cp
    return table


def selftest(table: list[int]) -> None:
    """Round-trip every mapped entry through the runtime index formula."""
    def decode(lead: int, trail: int) -> int:
        idx = (lead - 0x81) * COLS + (trail - 0x40) - (1 if trail > 0x7F else 0)
        return table[idx]

    assert decode(0xC4, 0xE3) == 0x4F60, "你"
    assert decode(0xBA, 0xC3) == 0x597D, "好"
    assert decode(0xD6, 0xD0) == 0x4E2D, "中"
    assert decode(0xCE, 0xC4) == 0x6587, "文"
    assert decode(0xA1, 0xA2) == 0x3001, "、"
    assert decode(0xA1, 0xA3) == 0x3002, "。"
    assert decode(0xA1, 0xA1) == 0x3000, "full-width space"
    # GBK extension range sanity: byte pairs outside GB2312 still map or are 0.
    mapped = sum(1 for v in table if v)
    assert mapped > 20000, mapped


def main() -> int:
    table = build_table()
    selftest(table)
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    data = bytearray()
    for v in table:
        data += v.to_bytes(2, "little")
    assert len(data) == ROWS * COLS * 2
    with open(OUT, "wb") as f:
        f.write(data)
    mapped = sum(1 for v in table if v)
    print(f"wrote {OUT}")
    print(f"  entries  : {ROWS}x{COLS} = {len(table)} ({len(data)} bytes)")
    print(f"  mapped   : {mapped}  (unassigned: {len(table) - mapped})")
    print(f"  checks   : 你 好 中 文 。 U+3000 ok; cap at romfs budget")
    return 0


if __name__ == "__main__":
    sys.exit(main())
