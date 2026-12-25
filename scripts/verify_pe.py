#!/usr/bin/env python3
"""
verify_pe.py - Pure-stdlib PE header & Windows XP import compatibility auditor.

Verifies that built executables are:
  - 32-bit x86 (Machine == 0x14c)
  - Windows XP compatible (OS/Subsystem == 5.1)
  - Zero CRT dependencies
  - Only importing allowed Windows XP system DLLs and non-Vista+ APIs
"""

from __future__ import annotations

import struct
import sys
from pathlib import Path

ALLOWED_DLLS = {
    "kernel32.dll",
    "ws2_32.dll",
    "advapi32.dll",
    "secur32.dll",
    "crypt32.dll",
}

FORBIDDEN_VISTA_APIS = {
    "inet_pton",
    "inet_ntop",
    "getaddrinfo",
    "GetTickCount64",
    "InitializeSRWLock",
    "AcquireSRWLockExclusive",
    "InitializeConditionVariable",
    "SleepConditionVariableCS",
    "CreateThreadpoolWork",
    "GetSystemTimePreciseAsFileTime",
    "RegGetValueA",
    "RegGetValueW",
    "K32EnumProcesses",
    "CancelIoEx",
    "SetFileInformationByHandle",
}


def rva_to_off(rva: int, sections: list[tuple[int, int, int, int]]) -> int:
    for vaddr, vsize, raw_ptr, raw_size in sections:
        span = max(vsize, raw_size)
        if vaddr <= rva < vaddr + span:
            return raw_ptr + (rva - vaddr)
    raise ValueError(f"RVA 0x{rva:x} not mapped in any section")


def read_cstr(data: bytes, off: int) -> str:
    end = data.find(b"\x00", off)
    if end == -1:
        end = len(data)
    return data[off:end].decode("ascii", errors="replace")


def audit_pe(path: Path) -> bool:
    data = path.read_bytes()
    if data[:2] != b"MZ":
        print(f"FAIL {path}: missing MZ signature")
        return False

    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe_off:pe_off + 4] != b"PE\x00\x00":
        print(f"FAIL {path}: missing PE signature")
        return False

    coff_off = pe_off + 4
    machine, num_sections, _, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", data, coff_off)
    opt_off = coff_off + 20
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic != 0x10B:
        print(f"FAIL {path}: not PE32 (magic=0x{magic:x})")
        return False

    os_maj, os_min = struct.unpack_from("<HH", data, opt_off + 40)
    sub_maj, sub_min = struct.unpack_from("<HH", data, opt_off + 48)
    subsys = struct.unpack_from("<H", data, opt_off + 68)[0]
    num_rva = struct.unpack_from("<I", data, opt_off + 92)[0]

    imp_rva, imp_size = (0, 0)
    if num_rva > 1:
        imp_rva, imp_size = struct.unpack_from("<II", data, opt_off + 96 + 8)

    sec_off = opt_off + opt_size
    sections = []
    for i in range(num_sections):
        so = sec_off + i * 40
        vsize, vaddr, raw_size, raw_ptr = struct.unpack_from("<IIII", data, so + 8)
        sections.append((vaddr, vsize, raw_ptr, raw_size))

    ok = True
    if machine != 0x14C:
        print(f"FAIL {path}: Machine=0x{machine:x} (expected 0x14c x86)")
        ok = False
    if (os_maj, os_min) != (5, 1) or (sub_maj, sub_min) != (5, 1):
        print(f"FAIL {path}: OS={os_maj}.{os_min} Subsystem={sub_maj}.{sub_min} (expected 5.1)")
        ok = False

    print(f"=== {path.name} ({len(data):,} bytes) ===")
    print(f"  Machine=0x{machine:x} OS={os_maj}.{os_min} Subsystem={sub_maj}.{sub_min} Type={subsys}")

    if imp_rva and imp_size:
        desc_off = rva_to_off(imp_rva, sections)
        while True:
            oft, _, _, name_rva, ft = struct.unpack_from("<IIIII", data, desc_off)
            if oft == 0 and name_rva == 0 and ft == 0:
                break
            dll_name = read_cstr(data, rva_to_off(name_rva, sections))
            if dll_name.lower() not in ALLOWED_DLLS:
                print(f"  FAIL: disallowed DLL import: {dll_name}")
                ok = False

            thunk_rva = oft if oft else ft
            thunk_off = rva_to_off(thunk_rva, sections)
            funcs = []
            while True:
                val = struct.unpack_from("<I", data, thunk_off)[0]
                if val == 0:
                    break
                if val & 0x80000000:
                    funcs.append(f"ord_{val & 0xFFFF}")
                else:
                    fname = read_cstr(data, rva_to_off(val + 2, sections))
                    funcs.append(fname)
                    if fname in FORBIDDEN_VISTA_APIS:
                        print(f"  FAIL: Vista+ API imported: {dll_name}!{fname}")
                        ok = False
                thunk_off += 4
            print(f"  {dll_name}: {len(funcs)} imports")
            desc_off += 20

    print(f"  Result: {'PASS' if ok else 'FAIL'}")
    return ok


def main() -> int:
    if len(sys.argv) < 2:
        print(f"Usage: {sys.argv[0]} <exe> [exe ...]", file=sys.stderr)
        return 2
    all_ok = True
    for p in sys.argv[1:]:
        if not audit_pe(Path(p)):
            all_ok = False
    return 0 if all_ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
