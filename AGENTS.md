# AGENTS.md — FullMetalShojo

Instructions for coding agents working in this repository (**Taito Type X Zero / Groove Coaster** 4.71 code / 4.74 data, native Windows XP Embedded setup kit).

## Repository Map

| Path | Purpose |
|---|---|
| `build.cmd` | Builds `dist\boot.exe` and `dist\gc_server.exe` with MSVC x86 (zero-CRT, XP 5.1) |
| `src\boot\gc_prime.c` | Real-dongle `COM1` primer (Pre + Phase 0/1/2), SNTP UDP/123 sync, launcher (`boot.exe`) |
| `src\server\gc_server.c` | Local HTTP (`:80`) + Schannel HTTPS (`:443`) NESYS server & cert installer (`gc_server.exe`) |
| `config\hosts`, `config\hosts.remote.example` | NESYS domain redirect templates (local/offline `127.0.0.1` vs remote LAN IP) |
| `scripts\patch_game.py` | Reproducible GC 4.71 `game.exe` patcher (`v5` / `v6` / `v7` / `online-only`, idempotent) |
| `scripts\gen_certs.py` | XP-compatible MD5 CA/leaf certificate + `PBE-SHA1-3DES` PFX generator |
| `scripts\make_xp_lnk.py` | Pre-XP ANSI MS-SHLLINK v1 `.lnk` creator/patcher (supports `--args`) |
| `scripts\verify_pe.py` | Pure-stdlib PE32 / XP `5.1` / import allowlist auditor |
| `scripts\deploy_clone.ps1` | Deploys `Local`, `Remote`, or `Offline` mode to an attached clone drive |
| `scripts\cabinet\*` | Cabinet-runnable helpers (`gc-maint-1.cmd`, `gc-maint-2.cmd`, `create_shortcut.vbs`) |
| `tools\jvs_sniff.py` | Passive two-adapter RS-232 `COM1`/JVS sniffer (diagnostics only, never TX) |
| `docs\PATCHES.md`, `docs\TROUBLESHOOTING.md` | Byte-level patch reference, AIC root cause, and solved cabinet gotchas |

## Build & Windows XP Embedded Constraints

- **Compiler flags:** MSVC x86 `/nologo /O2 /GS- /Zl /W3` linked with `/NODEFAULTLIB /SUBSYSTEM:CONSOLE,5.01 /ENTRY:mainCRTStartup`. Keep **0 errors and 0 warnings**.
- **Zero CRT:** Do **not** call `printf`, `malloc`, `fopen`, `strlen`, etc. Keep `#pragma function(memcpy, memset)` and the existing Win32/helper implementations.
- **No hidden CRT helpers:**
  - Keep all local stack frames `< 4096` bytes (avoids `__chkstk`).
  - Avoid 64-bit integer `/` or `%` (avoids `__aulldiv` / `__alldiv`).
- **Allowed XP imports only:** `KERNEL32.dll`, `WS2_32.dll`, `ADVAPI32.dll`, `SECUR32.dll`, `CRYPT32.dll`. Never introduce Vista+ APIs (`inet_pton`, `inet_ntop`, `getaddrinfo`, `GetTickCount64`, `InitializeSRWLock`, etc.).
- **Winsock header & options:** Always `#include <winsock2.h>` **before** `<windows.h>` (with `#define _WINSOCK_DEPRECATED_NO_WARNINGS` for `inet_addr`/`gethostbyname`). On Windows, `SO_RCVTIMEO` and `SO_SNDTIMEO` take `DWORD` milliseconds, **not** `struct timeval`.
- **Cut-down XPe environment:** `reg.exe`, `taskmgr.exe`, `shutdown.exe`, `certutil.exe`, and `.NET` are **absent**. Only rely on `cmd`, `ewfmgr`, `sndvol32`, `cscript`/`wscript`, `rundll32`, `mshta`, and Explorer.
- **Certificates (XP CryptoAPI):**
  - Must be signed with **MD5** (`md5WithRSAEncryption`), valid `2000-01-01` to `2049-12-31` (dead CMOS clocks default to 2002).
  - Export PFX with `-keypbe PBE-SHA1-3DES -certpbe PBE-SHA1-3DES -macalg sha1` (empty password). Do **not** pass OpenSSL `-legacy`.
  - Never import certificates into `MY\.Default` (causes a 10s stall in `NesysService.exe`). Use only `LocalMachine\Root`, `LocalMachine\My`, and `CurrentUser\My`.
- **Python scripts:** Everything under `scripts\` must stay **Python 3 stdlib-only** (no third-party packages like `pefile` or `capstone`). Only `tools\jvs_sniff.py` uses `pyserial`.
- **PowerShell 5.1 compatibility:** `scripts\deploy_clone.ps1` must stay compatible with Windows PowerShell 5.1 (no `&&`/`||`, no PowerShell 7+-only syntax).

## Cabinet Drive, EWF & Hardware Rules

- **Partition map (all 4 MBR primary slots are used):**
  - Cabinet `C:` (typically workbench `D:`): XPe, **EWF-protected** (runtime writes are discarded on reboot).
  - Cabinet `D:` (typically workbench `E:`): persistent NTFS (`D:\system`, `D:\gc-server\`, logs, maint scripts).
  - Cabinet `Z:` (typically workbench `F:`): persistent NTFS (`Z:\GC\`).
  - Partition 4 (hidden): **EWF metadata** — **do not touch**.
  - Never convert the MBR disk to a Dynamic Disk.
- **BIOS:** Requires a **PS/2 keyboard** (USB keyboards do not work at the BIOS prompt). Password is **`KAMIGO`**. BIOS security must be **OFF** for cloned drives to boot.
- **Dongle files:** Never delete or alter `C:\ZEROBoot.exe` or `C:\zero\*` — `boot.exe` reads them to prime the real dongle.
- **Config encoding:** Preserve **CRLF** line endings and **Shift-JIS** comments when editing `Z:\GC\data\system.cfg`.
- **Tutorial song IDs:** Keep `{120, 950, 951, 952}` excluded from server music lists (`920` playable songs) and keep `0x256AEE` intact in `game.exe`.

## Scope & Safety Boundaries

- **Never commit** proprietary Taito binaries/data (`game.exe`, `ZEROBoot.exe`, `K92X0249_AIC.bin`, `*.dat`), private keys/PFX/certs (`certs\`, `*.key`, `*.pfx`, `*.cer`), personal card data (`cards\`), logs, or build outputs (`build\`, `dist\`).
- **Dongle scope:** `boot.exe` only primes the **real physical dongle** on `COM1` (Pre + Phase 0/1/2 from `ttx0/gamecrypt`). Do **not** reverse, emulate, or replay the runtime `0x80–0x9f` security protocol.
- **Workbench safety:** Never run `dist\boot.exe` on a workbench PC without `--selftest` or `--ntp-test` (otherwise it attempts to modify the host clock, open `COM1`, start `gc_server.exe`, and launch `game.exe`).
- **ACLs:** Never bypass Windows ACLs on clone drives (`C:` system files or `game.exe`). Stage into `Z:\notes\` and give the user elevated `Copy-Item` commands.

## Verification Checklist

Run these after modifying code, scripts, or patches:

1. **Build & PE/XP audit:**
   ```powershell
   cmd /c build.cmd
   python scripts\verify_pe.py dist\boot.exe dist\gc_server.exe
   ```
   Confirm `0` errors, `0` warnings, `PASS` for both binaries (x86 PE32, OS/Subsystem `5.1`, allowed XP DLLs only, zero Vista+ APIs).
2. **`boot.exe` safe tests:**
   ```powershell
   dist\boot.exe --selftest
   dist\boot.exe --ntp-test
   ```
   Confirm exit `0`, `PASS: NTP_CONV`, `ALL SELFTESTS PASSED`, and `system clock NOT modified`.
3. **Patcher verification** (when modifying `scripts\patch_game.py` — test in `%TEMP%` and clean up):
   - From clean decrypted 4.71 `game.exe` (`b13ca7bbfa6f4968555adc60a1b19839`):
     - `--preset v5` → `b650958a7756e9936947cac1c4000718`
     - `--preset v6` → `d7dde38a1c39f6d6b0e9cae7a3d94334`
     - `--preset v7` → `ff5ba47614fcd29bbf96c74818ce74ea`
   - Confirm idempotent upgrade `v5` → `v7` produces `ff5ba47614fcd29bbf96c74818ce74ea`.
4. **Cert & shortcut scripts** (when modified — test in `%TEMP%` and clean up):
   - `python scripts\gen_certs.py --out-dir $env:TEMP\gc-cert-test` (confirm `md5WithRSAEncryption`, `2000–2049`, all SANs, readable empty-password `.pfx`).
   - `python scripts\make_xp_lnk.py --create $env:TEMP\test.lnk --target Z:\GC\boot.exe --workdir Z:\GC --args "--no-server"`.
5. **Git hygiene:** Confirm `git status` shows no binaries, certs, keys, card saves, or `__pycache__`.
