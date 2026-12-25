# FullMetalShojo — Groove Coaster (Taito Type X Zero) Native XP Setup Kit

> [!CAUTION]
> The majority of the RE and codeing work in this project was done by an LLM. Eveything has been tested working on a real TTX0.
> I'm not responsible for any data loss or damage done to your hardware.

Everything needed to set up a **Taito Type X Zero Groove Coaster** (build **4.71** code / **4.74** data) cabinet from scratch on a cloned drive using the original **Windows XP Embedded (XPe)** install — with **no GC-Loader** required:

- **Real dongle priming + NTP clock sync** (`boot.exe`, zero-CRT Win32 x86)
- **Three deployment modes:**
  1. **Local on-cabinet server** (`gc_server.exe`, zero-CRT Win32 x86 HTTP `:80` + Schannel HTTPS `:443`) — no external PC or .NET needed
  2. **Remote LAN server** (e.g. `GC-local-server-rewrite` on another PC) — with automated MD5 Root CA import on boot
  3. **No server (pure offline mode)** — songs, difficulties, EXTRA, avatars, and jackets unlocked locally
- **Amusement IC (FeliCa / Aime / e-amuse / Banapassport) & NESiCA card support**
- **Full song, region (OVERSEA), difficulty (including EXTRA), avatar, title, skin, SE, navigator, and jacket unlock**
- **XP-compatible MD5 certificate generator, reproducible `game.exe` patcher, shortcut helper, PE/XP auditor, deploy script, and passive JVS sniffer**

> **No proprietary files are included.** You must supply your own legitimately dumped XPe drive image, decrypted Groove Coaster 4.71/4.74 game files, `ZEROBoot.exe` + `C:\zero\*` (for real-dongle priming), and official Taito AIC reader firmware update (`K92X0249_AIC.bin`).

---

## Deployment Modes

| Mode | Server | Card Login / Score Save | Card Reader (Test Mode) | NTP Sync | Shortcut Launched |
|---|---|---|---|---|---|
| **Local** *(default)* | On-cabinet `D:\gc-server\gc_server.exe` | Yes (saved in `D:\gc-server\cards\`) | Online (dongle primed) | Yes | `Z:\GC\boot.exe` |
| **Remote** | Another LAN PC (e.g. `GC-local-server-rewrite`) | Yes (on remote server) | Online (dongle primed) | Yes | `Z:\GC\boot.exe --remote-certs` |
| **Offline** *(with `boot.exe`)* | None | No | Online (dongle primed) | Yes | `Z:\GC\boot.exe --no-server` |
| **Offline** *(`-DirectGame`)* | None | No | Offline (Error 302 suppressed) | No | `Z:\GC\game.exe` |

---

## Repository Layout

```text
FullMetalShojo/
├── build.cmd                        # Build boot.exe + gc_server.exe (MSVC x86, XP 5.1, zero-CRT)
├── src/
│   ├── boot/gc_prime.c              # Dongle primer + SNTP time sync + launcher -> dist\boot.exe
│   └── server/gc_server.c           # Local NESYS HTTP/HTTPS server -> dist\gc_server.exe
├── config/
│   ├── hosts                        # Local/offline NESYS domain redirects -> 127.0.0.1
│   └── hosts.remote.example         # Template for pointing NESYS domains to a remote LAN PC
├── scripts/
│   ├── patch_game.py                # Reproducible GC 4.71 game.exe patcher (presets v5/v6/v7)
│   ├── gen_certs.py                 # XP-compatible MD5 CA/leaf certs + 3DES/SHA1 PFX exporter
│   ├── make_xp_lnk.py               # Pre-XP ANSI MS-SHLLINK v1 .lnk creator / patcher
│   ├── verify_pe.py                 # Pure-stdlib PE32 / XP 5.1 / import allowlist auditor
│   ├── deploy_clone.ps1             # Deploy Local, Remote, or Offline setup to an attached clone
│   └── cabinet/
│       ├── gc-maint-1.cmd           # Cabinet helper: disable EWF on C:
│       ├── gc-maint-2.cmd           # Cabinet helper: sndvol32 mixer setup + re-enable EWF on C:
│       └── create_shortcut.vbs      # Native XPe VBScript to create Startup shortcut (with args)
├── tools/
│   └── jvs_sniff.py                 # Passive two-adapter RS-232 COM1/JVS sniffer (diag only)
└── docs/
    ├── PATCHES.md                   # Complete byte-level patch table & AIC firmware root cause
    └── TROUBLESHOOTING.md           # Solved cabinet gotchas (EWF, IIS, TLS/MD5, Remote, Offline)
```

---

## Architecture & Partition Map

On a Type X Zero Groove Coaster drive, all **4 primary MBR slots** are occupied:

| Partition | Cabinet Letter | Typical Workbench Letter | Contents |
|---|---|---|---|
| 1 | `C:` (**EWF-protected**) | `D:` | Windows XPe, `C:\ZEROBoot.exe`, `C:\zero\*`, `hosts`, Startup shortcut |
| 2 | `D:` (persistent NTFS) | `E:` | `D:\system`, `D:\gc-server\` (server, certs, cards, logs), `D:\gc-prime.log`, maint scripts |
| 3 | `Z:` (persistent NTFS) | `F:` | Game directory `Z:\GC\` (`game.exe`, `boot.exe`, `data\`, genuine DLLs) |
| 4 | *(hidden)* | *(hidden)* | **EWF metadata partition — DO NOT touch** |

> **Warning:** Do **not** convert the MBR disk to a Dynamic Disk in Disk Management (it makes the drive unbootable on the cabinet) and do **not** modify Partition 4. Store `gc-server` on the persistent `D:` partition (`E:` on workbench).

### Boot Flow

1. BIOS (security **OFF**) → `ntldr` → Windows XPe (`Winlogon\Shell = explorer.exe`).
2. All Users Startup shortcut runs `Z:\GC\boot.exe` (working dir `Z:\GC`), or `Z:\GC\game.exe` in `-DirectGame` offline mode.
3. `boot.exe`:
   - Reads `C:\ZEROBoot.exe` and `C:\zero\*` and primes the **real physical dongle** on `COM1` (`115200 8N1`: Pre + Phase 0 + Phase 1 + Phase 2). Closes `COM1`.
   - Runs SNTP time sync (UDP/123) so a dead CMOS battery (e.g. `2002-01-29`) doesn't leave logs/card saves stuck in 2002. Non-fatal if offline.
   - **Local mode:** starts `D:\gc-server\gc_server.exe --data-dir D:\gc-server` hidden (`CREATE_NO_WINDOW`) and waits 500 ms.
   - **Remote mode (`--remote-certs`):** runs `D:\gc-server\gc_server.exe --data-dir D:\gc-server --install-certs-only` (waits up to 5s) to import `root.pfx` and set `DisableLocalServer = 1` without binding any ports.
   - **Offline mode (`--no-server`):** skips `gc_server.exe`.
   - Launches `Z:\GC\game.exe`.
4. `gc_server.exe` *(Local mode)*:
   - Stops IIS 5.1 (`W3SVC`) if running (frees TCP port 80).
   - Sets `HKLM\SOFTWARE\TAITO\DisableLocalServer = 1` and `NesysService` logging to `D:\gc-server\nesys-log`.
   - Imports MD5-signed `root.pfx` and `cert.pfx` into `LocalMachine\Root`, `LocalMachine\My`, and `CurrentUser\My`.
   - Serves HTTP `:80` and Schannel HTTPS `:443` with persistent flat-file card storage in `D:\gc-server\cards\<card_no>\`.

---

## Prerequisites

### Game Dump
- A clean and working dump of GC474 with omnimix applied

### Hardware / Cabinet
- **Full raw backup image** of the original failing drive before changing anything (`ddrescue`, Clonezilla, etc.).
- Working **real physical security dongle** connected on `COM1`.
- **PS/2 keyboard** (required to enter the TTX0 BIOS; USB keyboards do not work at the BIOS prompt).
- Cabinet **BIOS security / secure-boot set to OFF** (BIOS password: **`KAMIGO`**) — required to allow cloned drives to boot.
- Card reader flashed with the official Taito AIC firmware (`K92X0249_AIC.bin`, reports `Ver1.11`, MD5 `c5ddd051bbe4ff270b8f98eadf768819`) if you want Amusement IC support (see https://gitea.tendokyu.moe/szy73/tt-reader-flasher).
- Cloned drive attached to a Windows workbench PC (note the workbench letters assigned to cabinet `C:`, `D:`, `Z:`).

### Workbench Software
- **Visual Studio 2022 or 2019** (Community or Build Tools) with **MSVC x86 C/C++ tools**.
- **Python 3.10+** (all scripts use stdlib only — no `pip` packages required for building/patching/certs).
- **OpenSSL** (e.g. bundled with Git for Windows at `C:\Program Files\Git\usr\bin\openssl.exe`, or in `PATH`).
- Administrator access on the workbench PC for overwriting ACL-protected files on cabinet `C:` and `game.exe`.

---

### Cloning the drive

TTX0 Drives are locked with an ATA Password which is different for all drives and you have 2 ways to unlock the drive.

- Unlock the drive with the ATA Password from your dongle
- Swap the drive to a different PC after the TTX0 has unlocked it while keeping the drive powered on in the process



## Shared Setup Steps (All Modes)

### Step 0: Disable BIOS Security on the Cabinet

1. Connect a **PS/2 keyboard** to the Type X Zero motherboard (USB keyboards are not recognized at the BIOS prompt).
2. Enter BIOS setup on power-on with `INSERT` and unlock it with password **`KAMIGO`**.
3. Disable the BIOS **security / secure-boot** setting, then save and exit. This is required for cloned drives to boot.

### Step 1: Prepare the Cloned XPe Registry Hive (Offline on Workbench)

Load `<CabinetC>\WINDOWS\system32\config\SOFTWARE` and `SYSTEM` in `regedit` (*File → Load Hive*), apply these edits, then **Unload Hive**:

1. **Disable encrypted-volume filter** (`SYSTEM` hive):
   - `ControlSet001\Services\sysxdrive` → `Start = 4` (Disabled). *(Verify the service name matches the filter driver in `system32\drivers\`.)*
2. **Switch shell to Explorer** (`SOFTWARE` hive):
   - `Microsoft\Windows NT\CurrentVersion\Winlogon` → `Shell = explorer.exe`
   - Leave `AutoAdminLogon` intact so the cabinet logs in unattended.
3. **Remove missing `nwiz` Run entry** (`SOFTWARE` hive):
   - `Microsoft\Windows\CurrentVersion\Run` → delete `nwiz` (prevents a "cannot find nwiz.exe" popup on boot).
4. **Keep `C:\ZEROBoot.exe` and `C:\zero\*` untouched!** `boot.exe` reads them to prime the real dongle.

> **XPe note:** Windows XPe is heavily cut down (`reg.exe`, `taskmgr.exe`, `shutdown.exe`, and `.NET` are **absent**). Make registry edits offline on the workbench.

---

### Step 2: Prepare Game & System Directories

1. **System directory (`D:\system`):** Ensure `<CabinetD>\system` exists with the game's system tree (`CmdFile`, `DUA`, `eventlog`, `Service`, `option.txt`).
2. **Game directory (`Z:\GC`):** Copy the decrypted Groove Coaster 4.71/4.74 files into `<CabinetZ>\GC`.
   - **Keep** genuine DLLs (`D3DX9_43.dll`, `Dic32.dll`, `emxunit.dll`, `etLib2.dll`, `ftd2xx.dll`, `iDmacDrv32.dll`, `XIO.exe`, `zlib1.dll`, `NesysService.exe`, `game.dat`, `game.inf`, `data\`).
   - **Remove** any third-party loader shims/configs (`config.toml`, `card.txt`, `GCLoader-logs\`, `loader-log.txt`, `.dmp`).
   - Back up the clean decrypted `game.exe` (e.g. `game.exe.orig`).
3. **`Z:\GC\data\system.cfg`** (preserve **CRLF** line endings and **Shift-JIS** comments):
   - `WindowMode=0` (fullscreen)
   - `SkipMargin=48` (prevents stutter from 10 ms re-sync)
   - If audio timing feels shifted on the cabinet, set `JudgTimeOffset=0` and `GameTimeOffset=0`.

---

### Step 3: Build `boot.exe` and `gc_server.exe`

*(Skip if using Offline mode with `-DirectGame`.)*

```cmd
build.cmd
```

This compiles both binaries with MSVC x86 (`/O2 /GS- /Zl /NODEFAULTLIB /SUBSYSTEM:CONSOLE,5.01`), audits their PE headers and Windows XP import tables via `scripts\verify_pe.py`, and runs `dist\boot.exe --selftest`.

Expected imports (zero CRT, zero Vista+ APIs):
- `dist\boot.exe`: `KERNEL32.dll`, `WS2_32.dll`, `ADVAPI32.dll`
- `dist\gc_server.exe`: `KERNEL32.dll`, `WS2_32.dll`, `SECUR32.dll`, `CRYPT32.dll`, `ADVAPI32.dll`

Optional dry-run checks on the workbench (safe — never touches `COM1`, system clock, or `game.exe`):

```cmd
dist\boot.exe --selftest --base-dir D:\
dist\boot.exe --ntp-test
```

---

### Step 4: Patch `game.exe` (Build 4.71)

```cmd
python scripts\patch_game.py path\to\game.exe.orig -o dist\game.exe.v7 --preset v7
```

| Preset | Output MD5 | Description |
|---|---|---|
| `v5` | `b650958a7756e9936947cac1c4000718` | Song/difficulty/EXTRA/avatar unlock + reader error tolerance + timer freeze + hide offline text |
| `v6` | `d7dde38a1c39f6d6b0e9cae7a3d94334` | `v5` + Amusement IC (`0xC0 -> 0xC2` + 63-byte FeliCa IDm hex cave) |
| **`v7`** *(default)* | **`ff5ba47614fcd29bbf96c74818ce74ea`** | `v6` + remove OVERSEA region filter + unlock online card/key-locked songs |

The patcher is **idempotent** and validates original bytes before editing, so you can also upgrade an existing `v5` or `v6` executable straight to `v7`. See [docs/PATCHES.md](docs/PATCHES.md) for the complete byte-level breakdown.

---

## Mode A: Local On-Cabinet Server *(Default)*

No second PC needed — `boot.exe` primes the dongle, syncs time, starts `D:\gc-server\gc_server.exe`, and launches `game.exe`.

1. **Generate XP-compatible MD5 certificates:**
   ```cmd
   python scripts\gen_certs.py --out-dir dist\certs
   ```
   Creates `root.{cer,key,pfx}` (`CN=Taito Arcade Machine CA`) and `cert.{cer,key,pfx}` (`CN=GC local server`), signed with **MD5** (`md5WithRSAEncryption`), valid **2000-01-01 to 2049-12-31**, with SANs for all 6 NESYS domains, `localhost`, and `127.0.0.1`. PFX files use `PBE-SHA1-3DES` + `sha1` MAC (empty password).

2. **Deploy to the cloned drive** (replace `D:`, `E:`, `F:` with your workbench letters for cabinet `C:`, `D:`, `Z:`):
   ```powershell
   .\scripts\deploy_clone.ps1 -CabinetC D: -CabinetD E: -CabinetZ F: -Mode Local -GameExe dist\game.exe.v7
   ```
   If any file on `C:` or `game.exe` requires Administrator elevation, it stages the file in `Z:\notes\` and prints the exact elevated `Copy-Item` commands.

3. Continue to **Maintenance Boot & Verification** below.

---

## Mode B: Remote LAN Server (e.g. `GC-local-server-rewrite`)

Use this if you want to host a full-featured NESYS server (web UI, SQLite/Postgres DB, multi-cabinet) on another PC on your LAN.

1. **Generate XP-compatible MD5 certificates including the remote server's IP** (replace `192.168.1.100` with your server PC's static LAN IP):
   ```cmd
   python scripts\gen_certs.py --out-dir dist\certs --extra-ip 192.168.1.100
   ```
   > **Why not use the server's bundled cert?** Most modern servers ship SHA-256 certificates, which Windows XPe CryptoAPI **rejects**. Use the MD5-signed certs generated above.

2. **Configure the remote server PC (`192.168.1.100`):**
   - Copy `dist\certs\cert.pfx` (or `cert.cer` + `cert.key`) and `dist\certs\root.cer` onto the remote server PC.
   - For [`asesidaa/GC-local-server-rewrite`](https://github.com/asesidaa/GC-local-server-rewrite):
     - `server.json`: bind HTTP `:80` and HTTPS `0.0.0.0:443` using `cert.pfx` (empty password).
     - `database.json`: configure `CardDbName` and `MusicDbName` matching GC 4.74.
     - `game.json`: set version counts from your `Z:\GC\data\boot\*.dat` files (uint16 BE of the first 2 bytes of each `.dat`).
     - `webauth.json`: configure admin login for the web UI.
   - Open inbound **TCP ports 80 and 443** in the remote PC's firewall.

3. **Deploy to the cloned drive:**
   ```powershell
   .\scripts\deploy_clone.ps1 -CabinetC D: -CabinetD E: -CabinetZ F: -Mode Remote -RemoteServerIp 192.168.1.100 -GameExe dist\game.exe.v7
   ```
   What this does:
   - Writes `hosts` mapping all 6 NESYS domains to `192.168.1.100` (see [config/hosts.remote.example](config/hosts.remote.example)).
   - Deploys `Z:\GC\boot.exe`, `D:\gc-server\gc_server.exe`, and `D:\gc-server\certs\root.{cer,pfx}`.
   - Creates the Startup shortcut as `Z:\GC\boot.exe --remote-certs`, which runs `gc_server.exe --install-certs-only` at every boot (imports `root.pfx` into `LocalMachine\Root` and sets `DisableLocalServer = 1` without listening on ports 80/443 — survives EWF resets automatically).

   *(Alternative: if you prefer not to run `--remote-certs` on every boot, import `root.cer` once into `LocalMachine\Root` via `certmgr.msc` during the Step 7 EWF maintenance boot and set the Startup shortcut args to `--no-server`.)*

4. Continue to **Maintenance Boot & Verification** below.

---

## Mode C: No Server (Pure Offline Mode)

Use this if you want zero network/NESYS server dependency at all. All songs, difficulties (including EXTRA), avatars, titles, skins, SE, navigators, and folder jackets are unlocked client-side via `patch_game.py`.

Choose one of two launch styles:

- **Option C1 — Keep `boot.exe --no-server` *(Recommended)*:**
  - Keeps real-dongle priming (so Test Mode's **card reader stays online**), keeps optional NTP clock sync, and skips `gc_server.exe`.
  ```powershell
  .\scripts\deploy_clone.ps1 -CabinetC D: -CabinetD E: -CabinetZ F: -Mode Offline -GameExe dist\game.exe.v5
  ```
  *(You can also pass `dist\game.exe.v7` — it behaves identically offline while also being ready if you later add a server.)*

- **Option C2 — Direct `Z:\GC\game.exe` (`-DirectGame`):**
  - Launches `Z:\GC\game.exe` directly with no `boot.exe`, no dongle priming, no `gc_server.exe`, and no NTP sync. The card reader stays offline (Error 302 is suppressed by `reader-tolerate`).
  ```powershell
  .\scripts\deploy_clone.ps1 -CabinetC D: -CabinetD E: -CabinetZ F: -Mode Offline -DirectGame -GameExe dist\game.exe.v5
  ```

In both options, `deploy_clone.ps1` points all 6 NESYS domains to `127.0.0.1` in `hosts` so `NesysService.exe` fails fast into the game's native offline mode instead of hanging.

*(Non-JP XPe shortcut helper: `cscript //nologo D:\create_shortcut.vbs "Z:\GC\boot.exe" "Z:\GC" "--no-server"` or `"Z:\GC\game.exe" "Z:\GC"`.)*

---

## One-Time Cabinet Maintenance Boot (Audio + Profile Persistence)

Because `C:` is EWF-protected, XPe discards the `Administrator` profile on every reboot (causing the Start menu to auto-open) and reverts the audio mixer (no sound). Fix both in one maintenance cycle:

1. Boot the clone in the cabinet.
2. Run **`D:\gc-maint-1.cmd`** (runs `ewfmgr c: -disable`).
3. Restart via **Start → Shut Down → Restart**.
4. Run **`D:\gc-maint-2.cmd`** (opens `sndvol32` — unmute and set levels, test audio, press a key to run `ewfmgr c: -enable`).
5. Restart via **Start → Shut Down → Restart**.

---

## Cabinet Verification Checklist

1. Dongle connected, BIOS security **OFF**, Ethernet plugged in (for Remote mode or NTP clock sync).
2. Cabinet boots to desktop → launcher runs → `game.exe` starts.
3. Check `D:\gc-prime.log` *(when using `boot.exe`)*:
   - `RESULT: priming SUCCEEDED`
   - `NTP UTC=...` and `NTP: system clock updated` (when online)
   - **Local:** `started gc_server.exe PID=...`
   - **Remote:** `gc_server.exe --install-certs-only wait rc=0`
   - **Offline:** `--no-server specified; skipping local gc_server.exe`
   - `launched game.exe PID=...`
4. **Local/Remote:** Check `D:\gc-server\gc-server.log` (and remote server logs). In Test Mode → Card Reader Test, reader is online (`Ver1.11`) and tapping an AIC or NESiCA card shows a 16-char ID.
5. **Local/Remote in-game:** NESYS is online, card registers/logs in, Unlock Keys page opens without crashing, full credit saves, and all **920 playable songs** appear (`924` in `stage_param.dat` minus 4 tutorial IDs `{120, 950, 951, 952}`).
6. **Offline in-game:** Game goes straight to attract with no offline scroller banner, and all songs/difficulties/EXTRA/avatars/jackets are unlocked.

---

## CLI Reference

### `boot.exe`
| Flag | Description |
|---|---|
| `--selftest` | Run crypto, JVS, and NTP conversion unit tests without touching hardware |
| `--ntp-test` | Query NTP and print UTC time without modifying the clock or launching the game |
| `--no-ntp` | Skip NTP time sync during boot |
| `--ntp-server <host>` | Override default NTP server pool with a single host/IP |
| `--no-server` | Skip launching `D:\gc-server\gc_server.exe` (pure offline mode or pre-installed remote certs) |
| `--remote-certs` | Run `gc_server.exe --install-certs-only` (imports `root.pfx` + sets `DisableLocalServer=1`), then launch game without starting a local listener |
| `--no-launch` | Prime dongle and exit without starting `gc_server.exe` or `game.exe` |
| `--skip-preamble` | Skip BIOS/MBR preamble and start at Phase 0 |
| `--base-dir <path>` | Override `C:\` path for `ZEROBoot.exe` / `zero\*` (useful with `--selftest`) |
| `--port <name>` | Override serial port (default: `COM1`) |
| `--log <path>` | Override log file path (default: `D:\gc-prime.log`) |

### `gc_server.exe`
| Flag | Description |
|---|---|
| `--data-dir <path>` | Data directory holding `certs\`, `cards\`, `nesys-log\`, and `gc-server.log` (default: `D:\gc-server`) |
| `--http-port <port>` | Override HTTP listening port (default: `80`) |
| `--https-port <port>` | Override HTTPS listening port (default: `443`) |
| `--no-cert-install` | Skip importing PFX certificates into Windows certificate stores |
| `--install-certs-only` | Import `certs\root.pfx` and set `DisableLocalServer=1` + `NesysService` logging, then exit without binding ports (for remote LAN server mode) |

---

## Scope & Acknowledgements

- **Dongle scope:** `boot.exe` only primes the **real physical hardware dongle** on `COM1` using the Pre/Phase-0/Phase-1/Phase-2 initialization sequence from `ttx0/gamecrypt`. It does **not** reverse, emulate, or replay the runtime `0x80–0x9f` security protocol.
- **NESYS server protocol:** Ported to native XP C from [`asesidaa/GC-local-server-rewrite`](https://github.com/asesidaa/GC-local-server-rewrite).
- **Song/unlock patches:** Built on GC-Loader (`asesidaa/GCLoader-new`) 4.71 profiles and `bemanipatcher` (`gc4ex`) offsets ported to 4.71.
