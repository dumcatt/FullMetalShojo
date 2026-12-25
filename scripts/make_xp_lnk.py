#!/usr/bin/env python3
"""
make_xp_lnk.py - Create or patch a pre-XP ANSI MS-SHLLINK v1 .lnk shortcut.

Windows XPe's shell reliably reads plain ANSI MS-SHLLINK v1 shortcuts with
LinkInfo + WORKING_DIR and no Vista+ extra data blocks.

Usage:
  Create a new shortcut:
    python make_xp_lnk.py --create out.lnk --target Z:\GC\boot.exe --workdir Z:\GC

  Patch an existing shortcut (equal-length filename replacement, preserving
  its exact volume serial and ID list):
    python make_xp_lnk.py --patch-existing in.lnk out.lnk --from game.exe --to boot.exe
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

SHLLINK_HEADER_SIZE = 0x4C
SHLLINK_CLSID = bytes.fromhex("0114020000000000c000000000000046")

# LinkFlags
HAS_LINK_INFO = 0x00000002
HAS_WORKING_DIR = 0x00000010
HAS_ARGUMENTS = 0x00000020

# LinkInfoFlags
VOLUME_ID_AND_LOCAL_BASE_PATH = 0x00000001


def build_xp_lnk(target: str, workdir: str, vol_serial: int = 0x00000000, arguments: str = "") -> bytes:
    target_b = target.encode("ascii") + b"\x00"
    workdir_chars = workdir.encode("ascii")
    args_chars = arguments.encode("ascii")

    # Header (76 bytes)
    flags = HAS_LINK_INFO | HAS_WORKING_DIR
    if args_chars:
        flags |= HAS_ARGUMENTS
    header = struct.pack(
        "<I16sIIIIIIIIIIIHH",
        SHLLINK_HEADER_SIZE,
        SHLLINK_CLSID,
        flags,
        0,          # FileAttributes
        0, 0,       # CreationTime (FILETIME)
        0, 0,       # AccessTime
        0, 0,       # WriteTime
        0,          # FileSize
        0,          # IconIndex
        1,          # ShowCommand (SW_SHOWNORMAL)
        0,          # HotKey
        0,          # Reserved1
    )
    # Pad reserved fields to exact 76 bytes (Reserved2 + Reserved3 = 8 bytes)
    header += struct.pack("<II", 0, 0)
    assert len(header) == SHLLINK_HEADER_SIZE

    # VolumeID (drive fixed = 3, empty label)
    vol_label = b"\x00"
    vol_header_size = 16
    vol_id_size = vol_header_size + len(vol_label)
    volume_id = struct.pack("<IIII", vol_id_size, 3, vol_serial, vol_header_size) + vol_label

    # CommonPathSuffix (empty)
    common_suffix = b"\x00"

    # LinkInfo header (28 bytes)
    link_info_hdr_size = 28
    vol_id_off = link_info_hdr_size
    local_base_off = vol_id_off + len(volume_id)
    common_suffix_off = local_base_off + len(target_b)
    link_info_size = common_suffix_off + len(common_suffix)

    link_info = (
        struct.pack(
            "<IIIIIII",
            link_info_size,
            link_info_hdr_size,
            VOLUME_ID_AND_LOCAL_BASE_PATH,
            vol_id_off,
            local_base_off,
            0,                  # CommonNetworkRelativeLinkOffset
            common_suffix_off,
        )
        + volume_id
        + target_b
        + common_suffix
    )

    # StringData order per MS-SHLLINK: WORKING_DIR, then COMMAND_LINE_ARGUMENTS (ANSI)
    str_data = struct.pack("<H", len(workdir_chars)) + workdir_chars
    if args_chars:
        str_data += struct.pack("<H", len(args_chars)) + args_chars

    # TerminalBlock (4 zero bytes)
    terminal = struct.pack("<I", 0)
    return header + link_info + str_data + terminal


def patch_existing_lnk(data: bytes, old_name: str, new_name: str) -> tuple[bytes, list[int]]:
    if len(old_name) != len(new_name):
        raise ValueError(
            f"--from ({len(old_name)} bytes) and --to ({len(new_name)} bytes) must have equal length"
        )
    old_b = old_name.encode("ascii")
    new_b = new_name.encode("ascii")
    buf = bytearray(data)
    offsets: list[int] = []
    start = 0
    while True:
        idx = buf.find(old_b, start)
        if idx == -1:
            break
        buf[idx:idx + len(new_b)] = new_b
        offsets.append(idx)
        start = idx + len(new_b)
    return bytes(buf), offsets


def main() -> int:
    ap = argparse.ArgumentParser(description="Create or patch Windows XP .lnk shortcuts.")
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--create", type=Path, help="Create a new pre-XP ANSI .lnk file at this path")
    mode.add_argument("--patch-existing", nargs=2, metavar=("IN_LNK", "OUT_LNK"),
                      help="Replace equal-length target filename inside an existing .lnk")

    ap.add_argument("--target", default=r"Z:\GC\boot.exe", help="Target path (for --create)")
    ap.add_argument("--workdir", default=r"Z:\GC", help="Working directory (for --create)")
    ap.add_argument("--args", default="", help="Optional command-line arguments (for --create)")
    ap.add_argument("--volume-serial", default="0", help="Optional hex volume serial e.g. 0x8CDA6738")
    ap.add_argument("--from", dest="old_name", default="game.exe", help="Old filename (for --patch-existing)")
    ap.add_argument("--to", dest="new_name", default="boot.exe", help="New filename (for --patch-existing)")
    args = ap.parse_args()

    if args.create:
        vol_serial = int(args.volume_serial, 0)
        blob = build_xp_lnk(args.target, args.workdir, vol_serial, args.args)
        args.create.parent.mkdir(parents=True, exist_ok=True)
        args.create.write_bytes(blob)
        print(f"Created {args.create} ({len(blob)} bytes): target={args.target} workdir={args.workdir} args={args.args!r}")
        return 0

    in_path, out_path = Path(args.patch_existing[0]), Path(args.patch_existing[1])
    raw = in_path.read_bytes()
    patched, offsets = patch_existing_lnk(raw, args.old_name, args.new_name)
    if not offsets:
        print(f"ERROR: '{args.old_name}' not found in {in_path}", file=sys.stderr)
        return 1
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(patched)
    print(f"Patched {in_path} -> {out_path} ({len(patched)} bytes), offsets={[hex(o) for o in offsets]}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
