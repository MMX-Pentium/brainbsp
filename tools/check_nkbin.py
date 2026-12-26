#!/usr/bin/env python3
"""
MIT License — SHARP Brain CE 6.0 BSP (BRAINMX28)

Validates Windows CE B000FF\n binary images (NK.bin / EDSA1EXE.BIN), checks
record checksums, normalizes CE ARM virtual addresses to physical DRAM, detects
reserved-region overlaps, and optionally emits verified SD output + manifest.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import List, Optional, Tuple

BIN_MAGIC = b"B000FF\n"

# PW-SH1 i.MX28 physical DRAM layout (128 MiB: [0x40000000, 0x48000000))
DRAM_PA_START = 0x40000000
DRAM_PA_END = 0x48000000

# Default CE ARM OEMAddressTable windows for 128 MiB DRAM
DRAM_VA_CACHED_START = 0x80000000
DRAM_VA_CACHED_END = 0x88000000
DRAM_VA_UNCACHED_START = 0xA0000000
DRAM_VA_UNCACHED_END = 0xA8000000

# Reserved physical ranges that NK.bin records must NEVER overlap
DEFAULT_RESERVED_PA: List[Tuple[str, int, int]] = [
    ("EBOOT_AND_OAL_RESERVED_LOW_2M", 0x40000000, 0x40200000),
    ("DISPLAY_FRAMEBUFFER_HIGH_2M", 0x47E00000, 0x48000000),
]

# Allowed kernel load region (exclusive end)
DEFAULT_IMAGE_PA_MIN = 0x40200000
DEFAULT_IMAGE_PA_MAX = 0x47E00000


@dataclass
class BinRecord:
    index: int
    addr: int
    length: int
    checksum: int
    data: bytes
    pa_start: int
    pa_end: int


@dataclass
class BinImage:
    image_start: int
    image_length: int
    launch_addr: int
    launch_pa: int
    records: List[BinRecord]
    min_pa: int
    max_pa: int
    sha256: str
    file_size: int


def va_to_pa(addr: int) -> Optional[int]:
    """Normalize CE ARM cached/uncached virtual DRAM address (or PA) to PA."""
    if DRAM_VA_CACHED_START <= addr < DRAM_VA_CACHED_END:
        return DRAM_PA_START + (addr - DRAM_VA_CACHED_START)
    if DRAM_VA_UNCACHED_START <= addr < DRAM_VA_UNCACHED_END:
        return DRAM_PA_START + (addr - DRAM_VA_UNCACHED_START)
    if DRAM_PA_START <= addr < DRAM_PA_END:
        return addr
    return None


def parse_and_validate_bytes(
    raw: bytes,
    reserved_pa: Optional[List[Tuple[str, int, int]]] = None,
    allowed_pa_min: int = DEFAULT_IMAGE_PA_MIN,
    allowed_pa_max: int = DEFAULT_IMAGE_PA_MAX,
) -> BinImage:
    if reserved_pa is None:
        reserved_pa = DEFAULT_RESERVED_PA

    if len(raw) < 15:
        raise ValueError(f"File too small ({len(raw)} bytes) to be a CE BIN image.")
    if raw[:7] != BIN_MAGIC:
        raise ValueError(f"Invalid BIN magic: {raw[:7]!r} (expected {BIN_MAGIC!r}).")

    image_start, image_length = struct.unpack_from("<II", raw, 7)
    img_pa_start = va_to_pa(image_start)
    if img_pa_start is None:
        raise ValueError(f"Header dwImageStart 0x{image_start:08X} is outside mapped DRAM.")
    if image_length == 0:
        raise ValueError("Header dwImageLength is 0.")
    img_pa_end = img_pa_start + image_length
    if img_pa_end > DRAM_PA_END or img_pa_end < img_pa_start:
        raise ValueError(
            f"Header span [PA 0x{img_pa_start:08X}, 0x{img_pa_end:08X}) exceeds DRAM."
        )
    if img_pa_start < allowed_pa_min or img_pa_end > allowed_pa_max:
        raise ValueError(
            f"Header span [PA 0x{img_pa_start:08X}, 0x{img_pa_end:08X}) outside "
            f"allowed region [0x{allowed_pa_min:08X}, 0x{allowed_pa_max:08X})."
        )
    for rname, rstart, rend in reserved_pa:
        if img_pa_start < rend and img_pa_end > rstart:
            raise ValueError(
                f"Header span [PA 0x{img_pa_start:08X}, 0x{img_pa_end:08X}) overlaps "
                f"reserved region {rname} [0x{rstart:08X}, 0x{rend:08X})."
            )

    offset = 15
    records: List[BinRecord] = []
    launch_addr: Optional[int] = None
    rec_idx = 0

    while offset < len(raw):
        if offset + 12 > len(raw):
            raise ValueError(f"Truncated record header at offset 0x{offset:X}.")
        rec_addr, rec_len, rec_chk = struct.unpack_from("<III", raw, offset)
        offset += 12

        if rec_addr == 0:
            if rec_chk != 0:
                raise ValueError(
                    f"Terminator record has non-zero checksum 0x{rec_chk:08X}."
                )
            launch_addr = rec_len
            break

        if offset + rec_len > len(raw):
            raise ValueError(
                f"Record #{rec_idx} at 0x{rec_addr:08X} claims {rec_len} bytes, "
                f"exceeding file size {len(raw)}."
            )
        payload = raw[offset : offset + rec_len]
        offset += rec_len

        calc_chk = sum(payload) & 0xFFFFFFFF
        if calc_chk != rec_chk:
            raise ValueError(
                f"Record #{rec_idx} checksum mismatch at 0x{rec_addr:08X}: "
                f"got 0x{calc_chk:08X}, header 0x{rec_chk:08X}."
            )

        rec_pa = va_to_pa(rec_addr)
        if rec_pa is None:
            raise ValueError(
                f"Record #{rec_idx} address 0x{rec_addr:08X} is outside mapped DRAM."
            )
        rec_pa_end = rec_pa + rec_len
        if rec_pa_end < rec_pa or rec_pa_end > DRAM_PA_END:
            raise ValueError(
                f"Record #{rec_idx} [PA 0x{rec_pa:08X}, 0x{rec_pa_end:08X}) exceeds DRAM."
            )

        if rec_pa < allowed_pa_min or rec_pa_end > allowed_pa_max:
            raise ValueError(
                f"Record #{rec_idx} [PA 0x{rec_pa:08X}, 0x{rec_pa_end:08X}) outside "
                f"allowed region [0x{allowed_pa_min:08X}, 0x{allowed_pa_max:08X})."
            )

        for rname, rstart, rend in reserved_pa:
            if rec_pa < rend and rec_pa_end > rstart:
                raise ValueError(
                    f"Record #{rec_idx} [PA 0x{rec_pa:08X}, 0x{rec_pa_end:08X}) overlaps "
                    f"reserved region {rname} [0x{rstart:08X}, 0x{rend:08X})."
                )

        records.append(
            BinRecord(
                index=rec_idx,
                addr=rec_addr,
                length=rec_len,
                checksum=rec_chk,
                data=payload,
                pa_start=rec_pa,
                pa_end=rec_pa_end,
            )
        )
        rec_idx += 1

    if launch_addr is None:
        raise ValueError("Missing BIN terminator record (rec_addr == 0).")
    if offset != len(raw):
        raise ValueError(
            f"Unexpected trailing bytes after terminator: {len(raw) - offset} bytes."
        )
    if not records:
        raise ValueError("BIN image contains zero data records.")

    launch_pa = va_to_pa(launch_addr)
    if launch_pa is None:
        raise ValueError(f"dwLaunchAddr 0x{launch_addr:08X} is outside mapped DRAM.")

    in_loaded = any(r.pa_start <= launch_pa < r.pa_end for r in records)
    if not in_loaded:
        raise ValueError(
            f"dwLaunchAddr 0x{launch_addr:08X} (PA 0x{launch_pa:08X}) does not point "
            "into any loaded record."
        )

    for rname, rstart, rend in reserved_pa:
        if rstart <= launch_pa < rend:
            raise ValueError(
                f"dwLaunchAddr PA 0x{launch_pa:08X} lies inside reserved region {rname}."
            )

    min_pa = min(r.pa_start for r in records)
    max_pa = max(r.pa_end for r in records)
    if min_pa < img_pa_start or max_pa > img_pa_end:
        raise ValueError(
            f"Records span [PA 0x{min_pa:08X}, 0x{max_pa:08X}) exceeds header span "
            f"[PA 0x{img_pa_start:08X}, 0x{img_pa_end:08X})."
        )

    return BinImage(
        image_start=image_start,
        image_length=image_length,
        launch_addr=launch_addr,
        launch_pa=launch_pa,
        records=records,
        min_pa=min_pa,
        max_pa=max_pa,
        sha256=hashlib.sha256(raw).hexdigest(),
        file_size=len(raw),
    )


def build_bin_bytes(
    image_start: int,
    image_length: int,
    records: List[Tuple[int, bytes]],
    launch_addr: int,
) -> bytes:
    parts = [BIN_MAGIC, struct.pack("<II", image_start, image_length)]
    for addr, payload in records:
        chk = sum(payload) & 0xFFFFFFFF
        parts.append(struct.pack("<III", addr, len(payload), chk))
        parts.append(payload)
    parts.append(struct.pack("<III", 0, launch_addr, 0))
    return b"".join(parts)


def shift_bin_to_uncached(img: BinImage) -> bytes:
    """Shift cached 0x80xxxxxx BIN addresses by +0x20000000 to uncached 0xA0xxxxxx."""
    def shift_addr(a: int) -> int:
        if DRAM_VA_CACHED_START <= a < DRAM_VA_CACHED_END:
            return a + 0x20000000
        return a

    new_start = shift_addr(img.image_start)
    new_launch = shift_addr(img.launch_addr)
    new_recs = [(shift_addr(r.addr), r.data) for r in img.records]
    return build_bin_bytes(new_start, img.image_length, new_recs, new_launch)


def run_self_test() -> None:
    """Dynamically build valid and invalid CE BIN fixtures and assert checks."""
    # 1. Valid cached 0x80200000 image
    payload_a = b"\x00\x00\xA0\xE1" * 64  # ARM NOPs
    payload_b = b"\xFE\xFF\xFF\xEA" * 16  # ARM B .
    valid_raw = build_bin_bytes(
        image_start=0x80200000,
        image_length=0x00010000,
        records=[(0x80200000, payload_a), (0x80201000, payload_b)],
        launch_addr=0x80200000,
    )
    img = parse_and_validate_bytes(valid_raw)
    assert img.min_pa == 0x40200000
    assert img.launch_pa == 0x40200000
    assert len(img.records) == 2

    # 2. Shift cached -> uncached 0xA0200000 and re-validate
    shifted_raw = shift_bin_to_uncached(img)
    simg = parse_and_validate_bytes(shifted_raw)
    assert simg.image_start == 0xA0200000
    assert simg.launch_addr == 0xA0200000
    assert simg.launch_pa == 0x40200000

    # 3. Fail: overlap with lower reserved EBOOT region [0x40000000, 0x40200000)
    bad_low = build_bin_bytes(
        image_start=0x801F0000,
        image_length=0x00020000,
        records=[(0x801F0000, payload_a)],
        launch_addr=0x801F0000,
    )
    try:
        parse_and_validate_bytes(bad_low)
        raise AssertionError("Expected lower reserved overlap to fail!")
    except ValueError:
        pass

    # 4. Fail: overlap with upper reserved DISPLAY region [0x47E00000, 0x48000000)
    bad_high = build_bin_bytes(
        image_start=0x80200000,
        image_length=0x07D00000,
        records=[(0x80200000, payload_a), (0x87E00000, payload_b)],
        launch_addr=0x80200000,
    )
    try:
        parse_and_validate_bytes(bad_high)
        raise AssertionError("Expected upper DISPLAY overlap to fail!")
    except ValueError:
        pass

    # 5. Fail: checksum corruption
    corrupt = bytearray(valid_raw)
    corrupt[30] ^= 0xFF
    try:
        parse_and_validate_bytes(bytes(corrupt))
        raise AssertionError("Expected corrupted checksum to fail!")
    except ValueError:
        pass

    # 6. Fail: launch_addr not inside any loaded record
    bad_launch = build_bin_bytes(
        image_start=0x80200000,
        image_length=0x00010000,
        records=[(0x80200000, payload_a)],
        launch_addr=0x80208000,
    )
    try:
        parse_and_validate_bytes(bad_launch)
        raise AssertionError("Expected invalid launch_addr to fail!")
    except ValueError:
        pass

    # 7. Fail: records inside allowed range, but header span overlaps reserved region
    bad_hdr_span = build_bin_bytes(
        image_start=0x801F0000,
        image_length=0x00020000,
        records=[(0x80200000, payload_a)],
        launch_addr=0x80200000,
    )
    try:
        parse_and_validate_bytes(bad_hdr_span)
        raise AssertionError("Expected reserved-overlapping header span to fail!")
    except ValueError:
        pass

    print("check_nkbin.py self-test: ALL 7 CASES PASSED")


def main() -> int:
    parser = argparse.ArgumentParser(description="Validate CE 6.0 NK.bin / EDSA1EXE.BIN.")
    parser.add_argument("input", nargs="?", help="Path to NK.bin or EDSA1EXE.BIN")
    parser.add_argument("--out", help="Optional output path for verified EDSA1EXE.BIN")
    parser.add_argument(
        "--shift-uncached",
        action="store_true",
        help="Shift 0x80xxxxxx addresses to 0xA0xxxxxx when writing --out",
    )
    parser.add_argument("--manifest", help="Optional JSON manifest output path")
    parser.add_argument("--build-id", default="dev", help="Build ID string for manifest")
    parser.add_argument("--target", default="PW-SH1", help="Target model for manifest")
    parser.add_argument("--self-test", action="store_true", help="Run built-in unit tests")
    args = parser.parse_args()

    if args.self_test:
        run_self_test()
        return 0

    if not args.input:
        parser.error("input BIN path is required unless --self-test is given.")

    in_path = Path(args.input)
    raw = in_path.read_bytes()
    img = parse_and_validate_bytes(raw)

    out_bytes = shift_bin_to_uncached(img) if args.shift_uncached else raw
    out_img = parse_and_validate_bytes(out_bytes) if args.shift_uncached else img

    print(
        f"PASS: {in_path.name} ({out_img.file_size:,} bytes, {len(out_img.records)} records)\n"
        f"  Header : start=0x{out_img.image_start:08X} len=0x{out_img.image_length:08X}\n"
        f"  PA Span: [0x{out_img.min_pa:08X}, 0x{out_img.max_pa:08X}) "
        f"({(out_img.max_pa - out_img.min_pa) / 1024:.1f} KiB)\n"
        f"  Launch : VA=0x{out_img.launch_addr:08X} (PA=0x{out_img.launch_pa:08X})\n"
        f"  SHA256 : {out_img.sha256}"
    )

    if args.out:
        out_path = Path(args.out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_bytes(out_bytes)
        print(f"  Wrote  : {out_path}")

    if args.manifest:
        mpath = Path(args.manifest)
        mpath.parent.mkdir(parents=True, exist_ok=True)
        manifest = {
            "build_id": args.build_id,
            "target": args.target,
            "source_file": str(in_path),
            "output_file": str(args.out) if args.out else str(in_path),
            "shifted_uncached": bool(args.shift_uncached),
            "file_size": out_img.file_size,
            "sha256": out_img.sha256,
            "record_count": len(out_img.records),
            "image_start_va": f"0x{out_img.image_start:08X}",
            "image_length": f"0x{out_img.image_length:08X}",
            "launch_va": f"0x{out_img.launch_addr:08X}",
            "launch_pa": f"0x{out_img.launch_pa:08X}",
            "pa_min": f"0x{out_img.min_pa:08X}",
            "pa_max_excl": f"0x{out_img.max_pa:08X}",
        }
        mpath.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        print(f"  Manifest: {mpath}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
