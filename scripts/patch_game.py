#!/usr/bin/env python3
"""
patch_game.py - Reproducible patcher for Groove Coaster 4.71 game.exe (TTX0).

Applies verified static patches (file offsets; .text file offset = RVA - 0xC00,
ImageBase 0x400000) with exact original-byte verification and idempotency so
partially patched builds (e.g. v5) can be upgraded directly to v7.

Clean decrypted build 4.71 game.exe:
  Size: 3,691,008 bytes
  MD5:  b13ca7bbfa6f4968555adc60a1b19839

Known milestone MD5 hashes:
  orig     : b13ca7bbfa6f4968555adc60a1b19839
  unlocked : bdc078a5cc284d8e7cf72a2c9abd474a  (+ song-avail)
  reader   : 840dbf3085601f3415ac5b6327e23221  (+ reader-tolerate)
  bemani   : ea64addfefeb1b7e80f73dada30f2fa1  (+ bemani-unlock, fast-slow=judgement)
  v5       : b650958a7756e9936947cac1c4000718  (+ extra-unlock, hide-offline, timer-freeze)
  v6       : d7dde38a1c39f6d6b0e9cae7a3d94334  (+ aic-card)
  v7       : ff5ba47614fcd29bbf96c74818ce74ea  (+ online-unlock)

Stdlib only (no external packages required).
"""

from __future__ import annotations

import argparse
import hashlib
import sys
from pathlib import Path
from typing import Dict, List, Tuple

EXPECTED_SIZE = 3_691_008

KNOWN_MD5: Dict[str, str] = {
    "b13ca7bbfa6f4968555adc60a1b19839": "orig (clean decrypted 4.71)",
    "bdc078a5cc284d8e7cf72a2c9abd474a": "unlocked (song-avail only)",
    "840dbf3085601f3415ac5b6327e23221": "reader-patched",
    "ea64addfefeb1b7e80f73dada30f2fa1": "bemani-ported",
    "b650958a7756e9936947cac1c4000718": "v5",
    "d7dde38a1c39f6d6b0e9cae7a3d94334": "v6 (+ Amusement IC)",
    "ff5ba47614fcd29bbf96c74818ce74ea": "v7 (+ full online/region unlock)",
}

# Each patch entry is (file_offset, original_hex, patched_hex, description)
PatchEntry = Tuple[int, str, str, str]

AIC_CAVE_HEX = (
    "8B 54 24 08 "          # mov  edx, [esp+8]      ; src = resp+8
    "6A 10 59 "             # push 16; pop ecx
    "8A 44 0A FF "          # mov  al, [edx+ecx-1]   ; check_loop
    "2C 30 3C 09 77 07 "    # sub  al, '0'; cmp al, 9; ja use_idm
    "E2 F4 "                # loop check_loop
    "E9 6C F2 E5 FF "       # jmp  0x509c40          ; tail-call memcpy
    "57 56 "                # push edi; push esi     ; use_idm
    "8B 7C 24 0C "          # mov  edi, [esp+0x0c]   ; dst = this+0x40
    "8D 72 F8 "             # lea  esi, [edx-8]      ; 8-byte FeliCa IDm
    "6A 08 59 "             # push 8; pop ecx
    "AC "                   # lodsb                  ; hex_loop
    "88 C4 C0 E8 04 "       # mov  ah, al; shr al, 4
    "3C 0A 1C 69 2F AA "    # nibble -> uppercase ASCII hex; stosb
    "88 E0 24 0F "          # mov  al, ah; and al, 0x0f
    "3C 0A 1C 69 2F AA "    # nibble -> uppercase ASCII hex; stosb
    "E2 E8 "                # loop hex_loop
    "5E 5F C3"              # pop  esi; pop edi; ret
)

PATCH_GROUPS: Dict[str, List[PatchEntry]] = {
    "song-avail": [
        (0x256C54, "0F 85 1D 02 00 00", "E9 1E 02 00 00 90", "Force song availability branch (GC-Loader 4.71)"),
    ],
    "reader-tolerate": [
        (0x0B15CD, "8B 51 18", "31 D2 90", "GWInputDeviceXio::GetErrorInfo reports error=0"),
        (0x0B3F8D, "74 31", "EB 31", "GWInputDeviceXio_BOOST skip latched error override"),
    ],
    "bemani-unlock": [
        (0x0298E0, "55 8B EC 51 89 4D", "B8 FF 00 00 00 C3", "Unlock non-EXTRA difficulties"),
        (0x1AC8C0, "74 33", "90 90", "Show folder jackets while offline"),
        (0x1BB58F, "E8 BC A9 E5 FF", "B8 01 00 00 00", "Avatar selectable gate #1"),
        (0x1BCA6C, "E8 DF 94 E5 FF", "B8 01 00 00 00", "Avatar selectable gate #2"),
        (0x1BF36B, "E8 E0 6B E5 FF", "B8 01 00 00 00", "Avatar selectable gate #3"),
        (0x1C1CBF, "E8 8C 42 E5 FF", "B8 01 00 00 00", "Avatar selectable gate #4"),
        (0x1C1D8F, "E8 BC 41 E5 FF", "B8 01 00 00 00", "Avatar selectable gate #5"),
        (0x1C3BB8, "E8 93 23 E5 FF", "B8 01 00 00 00", "Avatar selectable gate #6"),
        (0x1C3FE1, "E8 6A 1F E5 FF", "B8 01 00 00 00", "Avatar selectable gate #7"),
        (0x1C4037, "E8 14 1F E5 FF", "B8 01 00 00 00", "Avatar selectable gate #8"),
        (0x1C4CC4, "E8 87 12 E5 FF", "B8 01 00 00 00", "Avatar selectable gate #9"),
        (0x221550, "55 8B EC 83 EC 0C", "33 C0 40 C2 08 00", "Unlock avatars/titles/navs/skins/SE (ret 8)"),
        (0x2565BB, "75 22", "90 90", "Song unlock gate #2"),
        (0x256ECB, "75 5E", "90 90", "Song unlock gate #3"),
    ],
    "extra-unlock": [
        (0x256EA5, "74 18", "90 90", "EXTRA always available if chart exists (#1)"),
        (0x256F11, "74 18", "90 90", "EXTRA always available if chart exists (#2)"),
    ],
    "hide-offline": [
        (0x0332AE, "E8 1D 0F 1C 00", "90 90 90 90 90", "Hide 'currently offline' scroller"),
    ],
    "timer-freeze": [
        (0x02F722, "E8 99 4D 20 00", "D9 EE 90 90 90", "Countdown freeze #1"),
        (0x02F740, "E8 7B 4D 20 00", "D9 EE 90 90 90", "Countdown freeze #2"),
        (0x1A63B4, "E8 07 E1 08 00", "D9 EE 90 90 90", "Countdown freeze #3"),
        (0x1A63D3, "E8 E8 E0 08 00", "D9 EE 90 90 90", "Countdown freeze #4"),
        (0x1A77B4, "E8 07 CD 08 00", "D9 EE 90 90 90", "Countdown freeze #5"),
        (0x1A77D3, "E8 E8 CC 08 00", "D9 EE 90 90 90", "Countdown freeze #6"),
        (0x1AE384, "E8 37 61 08 00", "D9 EE 90 90 90", "Countdown freeze #7"),
        (0x1AE3A3, "E8 18 61 08 00", "D9 EE 90 90 90", "Countdown freeze #8"),
        (0x1B39D2, "E8 E9 0A 08 00", "D9 EE 90 90 90", "Countdown freeze #9"),
        (0x1B39F1, "E8 CA 0A 08 00", "D9 EE 90 90 90", "Countdown freeze #10"),
        (0x1B3C71, "E8 4A 08 08 00", "D9 EE 90 90 90", "Countdown freeze #11"),
        (0x1B3C90, "E8 2B 08 08 00", "D9 EE 90 90 90", "Countdown freeze #12"),
        (0x1BA504, "E8 B7 9F 07 00", "D9 EE 90 90 90", "Countdown freeze #13"),
        (0x1BA523, "E8 98 9F 07 00", "D9 EE 90 90 90", "Countdown freeze #14"),
        (0x1C0C05, "E8 B6 38 07 00", "D9 EE 90 90 90", "Countdown freeze #15"),
        (0x1C0C24, "E8 97 38 07 00", "D9 EE 90 90 90", "Countdown freeze #16"),
        (0x1C49F6, "E8 C5 FA 06 00", "D9 EE 90 90 90", "Countdown freeze #17"),
        (0x1C4A15, "E8 A6 FA 06 00", "D9 EE 90 90 90", "Countdown freeze #18"),
        (0x1C5B46, "E8 75 E9 06 00", "D9 EE 90 90 90", "Countdown freeze #19"),
        (0x1C5B65, "E8 56 E9 06 00", "D9 EE 90 90 90", "Countdown freeze #20"),
        (0x201022, "E8 99 34 03 00", "D9 EE 90 90 90", "Countdown freeze #21"),
        (0x201041, "E8 7A 34 03 00", "D9 EE 90 90 90", "Countdown freeze #22"),
        (0x201270, "E8 4B 32 03 00", "D9 EE 90 90 90", "Countdown freeze #23"),
        (0x20128F, "E8 2C 32 03 00", "D9 EE 90 90 90", "Countdown freeze #24"),
        (0x2013D4, "E8 E7 30 03 00", "D9 EE 90 90 90", "Countdown freeze #25"),
        (0x2013F3, "E8 C8 30 03 00", "D9 EE 90 90 90", "Countdown freeze #26"),
        (0x2043B6, "E8 05 01 03 00", "D9 EE 90 90 90", "Countdown freeze #27"),
        (0x2043D5, "E8 E6 00 03 00", "D9 EE 90 90 90", "Countdown freeze #28"),
        (0x206CA3, "E8 18 D8 02 00", "D9 EE 90 90 90", "Countdown freeze #29"),
        (0x206CC2, "E8 F9 D7 02 00", "D9 EE 90 90 90", "Countdown freeze #30"),
        (0x20A524, "E8 97 9F 02 00", "D9 EE 90 90 90", "Countdown freeze #31"),
        (0x20A543, "E8 78 9F 02 00", "D9 EE 90 90 90", "Countdown freeze #32"),
    ],
    "aic-card": [
        (0x0B2FA8, "C6 45 F2 C0", "C6 45 F2 C2", "Enable AIC bit (0x02) in JVS cmd 0x32 0x01"),
        (0x0B304A, "E8 F1 5F 05 00", "E8 6D 6D 1F 00", "Hook 0x61 serial copy -> cave VA 0x6aa9bc"),
        (0x2A9DBC, "00 " * 63, AIC_CAVE_HEX, "63-byte cave: ASCII digits -> memcpy, else hex IDm"),
    ],
    "online-unlock": [
        (0x256AB5, "0F 85 70 04 00 00", "90 90 90 90 90 90", "Remove OVERSEA region song filter"),
        (0x256BCA, "75 4D", "90 90", "Unlock online card/key-locked songs"),
    ],
    "fast-slow-great": [
        (0x243EEF, "74 11", "90 90", "Optional: also show fast/slow on GREAT"),
    ],
}

FAST_SLOW_MODES: Dict[str, PatchEntry] = {
    "judgement": (0x226750, "55 8B EC 83 EC", "33 C0 40 40 C3", "Fast/slow indicator near judgement text (return 2)"),
    "avatar":    (0x226750, "55 8B EC 83 EC", "33 C0 40 C3 90", "Fast/slow indicator near avatar (return 1)"),
}

PRESETS: Dict[str, List[str]] = {
    "v5":          ["song-avail", "reader-tolerate", "bemani-unlock", "fast-slow", "extra-unlock", "hide-offline", "timer-freeze"],
    "v6":          ["song-avail", "reader-tolerate", "bemani-unlock", "fast-slow", "extra-unlock", "hide-offline", "timer-freeze", "aic-card"],
    "v7":          ["song-avail", "reader-tolerate", "bemani-unlock", "fast-slow", "extra-unlock", "hide-offline", "timer-freeze", "aic-card", "online-unlock"],
    "online-only": ["aic-card", "online-unlock"],
}


def md5_hex(data: bytes | bytearray) -> str:
    return hashlib.md5(data).hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser(description="Patch Groove Coaster 4.71 game.exe (TTX0).")
    ap.add_argument("input", nargs="?", type=Path, help="Input decrypted game.exe")
    ap.add_argument("-o", "--output", type=Path, help="Output patched executable path")
    ap.add_argument("--preset", choices=sorted(PRESETS.keys()), default="v7",
                    help="Patch preset to apply (default: v7)")
    ap.add_argument("--only", help="Comma-separated list of patch groups to apply (overrides --preset)")
    ap.add_argument("--skip", help="Comma-separated list of patch groups to skip")
    ap.add_argument("--fast-slow-mode", choices=["judgement", "avatar", "none"], default="judgement",
                    help="Fast/slow indicator placement (default: judgement)")
    ap.add_argument("--fast-slow-great", action="store_true",
                    help="Enable optional fast/slow indicator on GREAT judgements")
    ap.add_argument("--dry-run", action="store_true", help="Verify and report without writing output")
    ap.add_argument("--list", action="store_true", help="List available presets and patch groups")
    args = ap.parse_args()

    if args.list:
        print("Presets:")
        for k, groups in PRESETS.items():
            print(f"  {k:12s}: {', '.join(groups)}")
        print("\nPatch groups:")
        for k, entries in PATCH_GROUPS.items():
            print(f"  {k:16s}: {len(entries):2d} site(s) - {entries[0][3]}")
        print(f"  {'fast-slow':16s}:  1 site  - Fast/slow indicator placement (judgement|avatar)")
        return 0

    if not args.input:
        ap.error("input path is required (or pass --list)")
    if not args.dry_run and not args.output:
        ap.error("-o/--output path is required (or pass --dry-run)")

    if args.only:
        groups = [g.strip() for g in args.only.split(",") if g.strip()]
    else:
        groups = list(PRESETS[args.preset])

    if args.fast_slow_great and "fast-slow-great" not in groups:
        groups.append("fast-slow-great")

    if args.skip:
        skip_set = {g.strip() for g in args.skip.split(",") if g.strip()}
        groups = [g for g in groups if g not in skip_set]

    if args.fast_slow_mode == "none":
        groups = [g for g in groups if g != "fast-slow"]

    valid_groups = set(PATCH_GROUPS.keys()) | {"fast-slow"}
    for g in groups:
        if g not in valid_groups:
            ap.error(f"unknown patch group: {g}")

    raw = args.input.read_bytes()
    in_md5 = md5_hex(raw)
    print(f"Input : {args.input} ({len(raw):,} bytes)")
    print(f"MD5   : {in_md5} ({KNOWN_MD5.get(in_md5, 'unknown/custom')})")

    if len(raw) != EXPECTED_SIZE:
        print(f"ERROR: expected {EXPECTED_SIZE:,} bytes (GC 4.71 game.exe), got {len(raw):,}", file=sys.stderr)
        return 1

    buf = bytearray(raw)
    applied_sites = 0
    already_sites = 0

    for g in groups:
        entries = [FAST_SLOW_MODES[args.fast_slow_mode]] if g == "fast-slow" else PATCH_GROUPS[g]
        g_applied = 0
        g_already = 0
        for off, orig_hex, new_hex, desc in entries:
            orig = bytes.fromhex(orig_hex)
            new = bytes.fromhex(new_hex)
            if len(orig) != len(new):
                print(f"INTERNAL ERROR: length mismatch in {g} @ 0x{off:06X}", file=sys.stderr)
                return 2
            cur = bytes(buf[off:off + len(orig)])
            if cur == orig:
                buf[off:off + len(new)] = new
                g_applied += 1
            elif cur == new:
                g_already += 1
            else:
                print(f"ERROR: byte mismatch in group '{g}' @ 0x{off:06X} ({desc})", file=sys.stderr)
                print(f"  expected orig: {orig.hex()}", file=sys.stderr)
                print(f"  expected new : {new.hex()}", file=sys.stderr)
                print(f"  found actual : {cur.hex()}", file=sys.stderr)
                return 1
        applied_sites += g_applied
        already_sites += g_already
        print(f"  [{g:16s}] applied={g_applied:2d}, already={g_already:2d}")

    out_md5 = md5_hex(buf)
    print(f"\nSites : applied={applied_sites}, already_present={already_sites}")
    print(f"Output: MD5 {out_md5} ({KNOWN_MD5.get(out_md5, 'custom patch combination')})")

    if args.dry_run:
        print("Dry-run: no file written.")
        return 0

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(buf)
    print(f"Wrote : {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
