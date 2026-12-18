#!/usr/bin/env python3
"""Build minimal synthetic SNOR_USER image for Nikon Z5 II C1.20 QEMU emulation.

Declared synthetic framing only (no camera calibration or per-unit data):
  1. 'ENDM' partition trailers from Z5 II partition table (eg2270 .data 0x4947DBC).
  2. Clean erased settings banks (0xFF) at 0x45E00000 and 0x461E0000 (checked by 0x40D735CC).
  3. 'CPAC' header magic at record 0x1f (0x462EBC00) and record 0x44 (0x46300400) (checked by 0x40F2FD90).
  4. Record 0x62 (0x47E80000) sensor version bytes at +0x117014 = 0x11, 0x00 (checked by 0x41146D70).
  5. Record 0x1c (0x462EB700) battery overheat thresholds (+0xe0 = 88 C, +0xe4 = 77 C).
"""
import argparse
import struct
from pathlib import Path

SNOR_BASE = 0x45980000
SNOR_SIZE = 0x02680000  # 0x45980000 .. 0x48000000
PART_TABLE_OFF = 0x4947DBC
PART_STRIDE = 0x28


def build_snor_user(fw_path: Path, out_path: Path) -> None:
    fw = fw_path.read_bytes()
    buf = bytearray(SNOR_SIZE)

    def put(va: int, payload: bytes, desc: str) -> None:
        off = va - SNOR_BASE
        assert 0 <= off and off + len(payload) <= SNOR_SIZE, f"OOB {va:#x}"
        buf[off : off + len(payload)] = payload
        print(f"  [+] {va:#010x} (off {off:#09x}, {len(payload):6d} B): {desc}")

    # 1. Partition ENDM trailers
    n_endm = 0
    for i in range(44):
        f = struct.unpack_from("<10I", fw, PART_TABLE_OFF + i * PART_STRIDE)
        base, size, body = f[1], f[5], f[6]
        if base < SNOR_BASE or body == 0 or body == size:
            continue
        at = base + body
        if SNOR_BASE <= at and at + 4 <= SNOR_BASE + SNOR_SIZE:
            buf[at - SNOR_BASE : at - SNOR_BASE + 4] = b"ENDM"
            n_endm += 1

    # Mirror partitions (secondary ENDM slots seen in Z5 II table)
    for va in (
        0x45A3FFFC,
        0x45A5FFFC,
        0x45C58000,
        0x45D3C0A6,
        0x45DBFFF8,
        0x45DDFFF8,
        0x45DFFFF8,
        0x462DFFFC,
        0x462FFFFC,
        0x4639FFFC,
        0x463C6200,
        0x46430000,
        0x46D70000,
        0x47838000,
        0x47FB0000,
    ):
        off = va - SNOR_BASE
        if 0 <= off <= SNOR_SIZE - 4:
            buf[off : off + 4] = b"ENDM"
    print(f"[*] Wrote {n_endm} partition ENDM trailers")

    # 2. Settings journal banks (0x45E00000, 0x461E0000, size 0x80000 each): erased NOR = 0xFF
    put(0x45E00000, b"\xFF" * 0x100, "settings bank A header (erased 0xFF for 0x40D735CC)")
    put(0x461E0000, b"\xFF" * 0x100, "settings bank B header (erased 0xFF for 0x40D735CC)")

    # 3. CPAC magic for record 0x1f and record 0x44
    put(0x462EBC00, b"CPAC", "record 0x1f CPAC magic (checked at 0x40F2FD90)")
    put(0x46300400, b"CPAC", "record 0x44 CPAC magic (checked at 0x40F2FDBC)")

    # 4. Sensor parameter block record 0x62 (0x47E80000): version bytes at +0x117014 = 0x11 0x00
    put(0x47E80000 + 0x117014, bytes([0x11, 0x00]), "record 0x62 sensor version 0x110 (checked at 0x41146D70)")

    # 5. Record 0x1c (0x462EB700): battery overheat trigger/recovery thresholds (+0xe0 = 88 C, +0xe4 = 77 C)
    put(0x462EB700 + 0xE0, struct.pack("<2I", 88, 77), "record 0x1c battery temp thresholds 88 C / 77 C")

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(buf)
    print(f"[*] Wrote {out_path} ({len(buf):,} bytes)")


def main() -> None:
    ap = argparse.ArgumentParser(description="Build synthetic SNOR_USER image for Nikon Z5 II C1.20 QEMU")
    ap.add_argument("--fw", required=True, type=Path, help="Path to stock eg2270_0120i0.bi")
    ap.add_argument("-o", "--out", required=True, type=Path, help="Output snor_user_z52.bin path")
    args = ap.parse_args()
    build_snor_user(args.fw, args.out)


if __name__ == "__main__":
    main()
