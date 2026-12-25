# Troubleshooting Guide

Common issues encountered on real Taito Type X Zero **Groove Coaster** XPe cabinets and how each was solved.

## Log Files to Check First

| Cabinet Path | Workbench Path (typical) | Contents |
|---|---|---|
| `D:\gc-prime.log` | `E:\gc-prime.log` | Dongle priming, NTP sync, `gc_server.exe` & `game.exe` launch PIDs |
| `D:\gc-server\gc-server.log` | `E:\gc-server\gc-server.log` | HTTP/HTTPS requests, cert import, `W3SVC` stop, card saves |
| `D:\gc-server\nesys-log\` | `E:\gc-server\nesys-log\` | `NesysService.exe` verbose log (`LogLevel=3`) |
| `D:\gc-maint.log` | `E:\gc-maint.log` | EWF disable/enable maintenance boot log |

---

## Issues & Solutions

### 1. Test Mode says "no connection with card reader" (even though reader hardware works)
- **Cause:** The security dongle and card reader share `COM1`. Without priming the real dongle, the game's first anti-tamper command fails and its XIO thread halts the bus, taking the already-enumerated reader offline.
- **Fix:** Always boot via `Z:\GC\boot.exe` (not `game.exe` directly), and ensure `C:\ZEROBoot.exe` and `C:\zero\*` remain intact on `C:`.

### 2. Warm reboot logs `BIOS sense node 0x80` timeout in `D:\gc-prime.log`
- **Cause:** On warm reboots the dongle may already be past the initial BIOS sense state.
- **Fix:** Current `gc_prime.c` logs a warning and continues straight to Phase 0 instead of aborting.

### 3. Card reader scans card, but rejects standard Amusement IC cards
- **Cause 1:** Reader firmware is not flashed with official Taito AIC firmware (`K92X0249_AIC.bin`, `Ver1.11`).
- **Cause 2:** Stock `game.exe` sends `0xC0` instead of `0xC2` in JVS cmd `0x32 0x01`, instructing the firmware to reject non-NESiCA FeliCa cards.
- **Fix:** Flash `K92X0249_AIC.bin` and patch `game.exe` with `--preset v7` (includes `aic-card`).

### 4. NESYS "network error" / `gc_server.exe` can't bind port 80
- **Cause:** Windows XPe ships with **IIS 5.1 (`W3SVC`)** running on port 80, and Taito's built-in local server registry flag may still be active.
- **Fix:** `gc_server.exe` automatically stops `W3SVC` and sets `HKLM\SOFTWARE\TAITO\DisableLocalServer = 1` on startup. Verify in `D:\gc-server\gc-server.log`.

### 5. NESYS "authentication error" or TLS handshake failure
- **Cause:** Windows XPe CryptoAPI **rejects SHA-256 certificates** and modern **AES-256 PFX files**. Also, installing into `MY\.Default` caused a 10-second stall in `NesysService`.
- **Fix:** Always generate certificates with `scripts\gen_certs.py` (uses `md5WithRSAEncryption`, `2000-01-01..2049-12-31`, `PBE-SHA1-3DES` + `sha1` MAC, empty password). `gc_server.exe` installs only into `LocalMachine\Root`, `LocalMachine\My`, and `CurrentUser\My`.
- Also confirm `C:\WINDOWS\system32\drivers\etc\hosts` contains all 6 NESYS domains mapped to `127.0.0.1` (`config\hosts`).

### 6. OpenSSL 3 fails with `unable to load provider legacy`
- **Cause:** Some OpenSSL 3 builds (such as Git for Windows) omit the legacy provider DLL.
- **Fix:** Do **not** pass `-legacy`. `gen_certs.py` explicitly passes `-keypbe PBE-SHA1-3DES -certpbe PBE-SHA1-3DES -macalg sha1`, all of which live in OpenSSL 3's default provider.

### 7. Unlock Keys page crashes the game
- **Cause:** Empty XML responses for `ReadUnlockReward` (`type=507`) and `ReadUnlockKeynum` (`type=509`).
- **Fix:** Current `gc_server.c` returns all 53 unlock reward entries with `2000-01-01` open dates.

### 8. Missing songs while online on an OVERSEA cabinet
- **Cause:** Two checks in `game.exe` (`0x256AB5` OVERSEA region filter, `0x256BCA` online lock gate) plus server music IDs stopping at `917` or using `2013-01-01` release dates (future relative to a reset `2002` CMOS clock).
- **Fix:** Use `patch_game.py --preset v7` and the current `gc_server.exe` (emits `music_id 1..1000` excluding `{120, 950, 951, 952}` with `2000-01-01` dates).

### 9. Cabinet clock reads `2002-01-29`
- **Cause:** Dead/reset CMOS battery.
- **Fix:** Current `boot.exe` automatically runs SNTP (UDP/123) after dongle priming and updates the UTC clock via `SetSystemTime`. If the cabinet is offline, it aborts quickly after a single 1s retry on `162.159.200.1` so boot never stalls. Test safely on your workbench with `dist\boot.exe --ntp-test`.

### 10. No sound or Start menu pops open on every boot
- **Cause:** EWF discards the `Administrator` profile (first-logon Start menu popup) and `ZEROBoot` previously initialized the winmm mixer on every boot.
- **Fix:** Run the one-time maintenance boot cycle (`D:\gc-maint-1.cmd` → restart → `D:\gc-maint-2.cmd` → unmute/adjust volume → restart).

### 11. `PermissionError` when overwriting files on `D:` (cabinet `C:`) or `game.exe`
- **Cause:** Those files are owned by `BUILTIN\Administrators`.
- **Fix:** Run PowerShell as Administrator when running the `Copy-Item` commands printed by `scripts\deploy_clone.ps1`.

### 12. Remote LAN server fails to connect or fails TLS handshake
- **Firewall:** Ensure the remote server PC allows inbound **TCP 80** and **TCP 443**.
- **Hosts file:** Confirm all 6 NESYS domains in `C:\WINDOWS\system32\drivers\etc\hosts` point to the remote server's LAN IP (see `config\hosts.remote.example`).
- **SHA-256 / SAN mismatch:** Windows XPe rejects SHA-256 certificates bundled with modern servers. Regenerate certs with `python scripts\gen_certs.py --extra-ip <SERVER_IP>` so the MD5 CA and leaf SAN include the server IP.
- **Root CA not trusted after reboot (EWF):** Deploy with `-Mode Remote` so the shortcut passes `boot.exe --remote-certs`, and verify `root.pfx installed` in `D:\gc-server\gc-server.log`.

### 13. Offline mode stalls on network screen or shows card reader offline
- **Stalls on login/network:** Ensure `C:\WINDOWS\system32\drivers\etc\hosts` maps all 6 NESYS domains to `127.0.0.1` (`config\hosts`) so `NesysService.exe` fails fast into offline mode.
- **Card reader offline in Test Mode:** If you used `-DirectGame` (launching `game.exe` directly), the dongle is never primed so the card reader stays offline (Error 302 is suppressed by `reader-tolerate`). Switch to `boot.exe --no-server` if you want the reader online offline.

### 14. Cloned drive won't boot / keyboard ignored in BIOS
- **Keyboard:** The TTX0 BIOS requires a **PS/2 keyboard** — USB keyboards do not work and may stall during POST/BIOS entry.
- **Password & setting:** Enter BIOS setup using password **`KAMIGO`**, disable the **security / secure-boot** setting, and save & exit. Without this, cloned drives will not boot.

### 15. Passive COM1 / JVS Bus Sniffing (Hardware Diagnostics)
`tools\jvs_sniff.py` listens passively with two RS-232 USB-serial adapters (RXD + GND only, never transmits):

```cmd
python tools\jvs_sniff.py --list
python tools\jvs_sniff.py --host-port COM5 --dev-port COM6 --note "boot capture"
python tools\jvs_sniff.py --replay captures\<date-time>\chunks.jsonl --full
python tools\jvs_sniff.py --selftest
```

Press **m** to insert markers and **q** to stop. Always use true RS-232 (±6–12 V) adapters — never bare 3.3/5 V TTL adapters.
