# Groove Coaster 4.71 `game.exe` Patch Reference

All offsets below are **file offsets** into the clean decrypted Groove Coaster build **4.71** `game.exe` (used with 4.74 data, `ImageBase = 0x400000`, `.text` file offset = `RVA - 0xC00`).

- **File size:** `3,691,008` bytes
- **Clean MD5:** `b13ca7bbfa6f4968555adc60a1b19839`

## Milestone Hashes

| Stage | MD5 | Added Groups |
|---|---|---|
| `orig` | `b13ca7bbfa6f4968555adc60a1b19839` | Clean decrypted 4.71 executable |
| `unlocked` | `bdc078a5cc284d8e7cf72a2c9abd474a` | `song-avail` |
| `reader-patched` | `840dbf3085601f3415ac5b6327e23221` | `reader-tolerate` |
| `bemani-ported` | `ea64addfefeb1b7e80f73dada30f2fa1` | `bemani-unlock`, `fast-slow=judgement` |
| `v5` | `b650958a7756e9936947cac1c4000718` | `extra-unlock`, `hide-offline`, `timer-freeze` |
| `v6` | `d7dde38a1c39f6d6b0e9cae7a3d94334` | `aic-card` |
| `v7` | `ff5ba47614fcd29bbf96c74818ce74ea` | `online-unlock` |

> **4.52 → 4.71 porting note:** Code matches `bemanipatcher` (`gc4ex.html`, 4.52) with a `0x70`-byte insertion between file offsets `0x1AC8C0` and `0x1BB51F`. Below that range offsets are unchanged; above it (verified through `0x256ECB`) add `+0x70`.

---

## Patch Groups

### `song-avail` (GC-Loader 4.71)
| File Offset | Original | Patched | Purpose |
|---|---|---|---|
| `0x256C54` | `0F 85 1D 02 00 00` | `E9 1E 02 00 00 90` | Force song availability branch |

### `reader-tolerate`
| File Offset | Original | Patched | Purpose |
|---|---|---|---|
| `0x0B15CD` | `8B 51 18` | `31 D2 90` | `GWInputDeviceXio::GetErrorInfo` reports error code `0` |
| `0x0B3F8D` | `74 31` | `EB 31` | `GWInputDeviceXio_BOOST` skips latched error override |

### `bemani-unlock`
| File Offset | Original | Patched | Purpose |
|---|---|---|---|
| `0x0298E0` | `55 8B EC 51 89 4D` | `B8 FF 00 00 00 C3` | Unlock all non-EXTRA difficulties |
| `0x1AC8C0` | `74 33` | `90 90` | Show folder jackets while offline |
| `0x1BB58F` .. `0x1C4CC4` (9 sites) | `E8 xx xx E5 FF` | `B8 01 00 00 00` | Allow selecting all avatars (`mov eax, 1`) |
| `0x221550` | `55 8B EC 83 EC 0C` | `33 C0 40 C2 08 00` | Unlock avatars/titles/navs/skins/SE (`return 1; ret 8`) |
| `0x2565BB` | `75 22` | `90 90` | Song unlock gate #2 |
| `0x256ECB` | `75 5E` | `90 90` | Song unlock gate #3 |

Avatar selectable sites (exact file offsets): `0x1BB58F`, `0x1BCA6C`, `0x1BF36B`, `0x1C1CBF`, `0x1C1D8F`, `0x1C3BB8`, `0x1C3FE1`, `0x1C4037`, `0x1C4CC4`.

### `fast-slow` (and optional `fast-slow-great`)
| File Offset | Original | Patched | Purpose |
|---|---|---|---|
| `0x226750` | `55 8B EC 83 EC` | `33 C0 40 40 C3` | Show fast/slow near judgement text (return 2) |
| `0x226750` *(alt)* | `55 8B EC 83 EC` | `33 C0 40 C3 90` | Show fast/slow near avatar (return 1) |
| `0x243EEF` *(opt)* | `74 11` | `90 90` | Also show fast/slow on GREAT (`--fast-slow-great`) |

### `extra-unlock`
| File Offset | Original | Patched | Purpose |
|---|---|---|---|
| `0x256EA5` | `74 18` | `90 90` | EXTRA always available if chart exists (site #1) |
| `0x256F11` | `74 18` | `90 90` | EXTRA always available if chart exists (site #2) |

### `hide-offline`
| File Offset | Original | Patched | Purpose |
|---|---|---|---|
| `0x0332AE` | `E8 1D 0F 1C 00` | `90 90 90 90 90` | Hide "currently offline" scrolling banner |

### `timer-freeze` (GC-Loader 4.71 `CountdownProfile`, 32 sites)
Replaces `call GlobalFrameDeltaSeconds` (`RVA 0x2350C0`) with `fldz; nop; nop; nop` (`D9 EE 90 90 90`). Only countdowns that have a button-confirm exit are frozen.

```text
0x02F722, 0x02F740,
0x1A63B4, 0x1A63D3, 0x1A77B4, 0x1A77D3, 0x1AE384, 0x1AE3A3,
0x1B39D2, 0x1B39F1, 0x1B3C71, 0x1B3C90, 0x1BA504, 0x1BA523,
0x1C0C05, 0x1C0C24, 0x1C49F6, 0x1C4A15, 0x1C5B46, 0x1C5B65,
0x201022, 0x201041, 0x201270, 0x20128F, 0x2013D4, 0x2013F3,
0x2043B6, 0x2043D5, 0x206CA3, 0x206CC2, 0x20A524, 0x20A543
```

---

## `aic-card` (Amusement IC Support, `v5 → v6`)

### Root Cause in `K92X0249_AIC.bin` (`Ver1.11`)
At firmware offset `0xEC83`, the reader checks **bit 1 (`0x02`)** of JVS command `0x32 0x01 <byte>`:
- `0xC0` (what stock `game.exe` sends): accepts only Taito NESiCA Red; rejects standard Amusement IC FeliCa cards with status bit `0x20`.
- `0xC2`: accepts any valid Amusement IC / FeliCa card and returns status bit `0x10` (OK), leaving the 8-byte FeliCa **IDm** at `0x61[0..7]` and raw `S_PAD0` at `0x61[8..23]` (skipping the `"7070..."` decimal conversion).

### Patches
| File Offset | VA | Original | Patched | Purpose |
|---|---|---|---|---|
| `0x0B2FA8` | `0x4B3BA8` | `C6 45 F2 C0` | `C6 45 F2 C2` | Enable AIC bit (`0x02`) in JVS cmd `0x32` |
| `0x0B304A` | `0x4B3C4A` | `E8 F1 5F 05 00` | `E8 6D 6D 1F 00` | Hook `0x61` serial copy → cave `0x6AA9BC` |
| `0x2A9DBC` | `0x6AA9BC` | 63× `00` | 63-byte cave | Format 8B IDm as 16 uppercase hex chars if not ASCII digits |

### Code Cave Disassembly (`VA 0x6AA9BC`, 63 bytes in 68B `.text` padding)
```asm
; copy_or_hex_idm(dst=[esp+4], src=[esp+8], len=[esp+12])
; src points to resp[8..23]; resp[0..7] is the 8-byte FeliCa IDm.
6aa9bc: mov  edx, [esp+8]
6aa9c0: push 0x10
6aa9c2: pop  ecx
check_loop:
6aa9c3: mov  al, [edx+ecx-1]
6aa9c7: sub  al, '0'
6aa9c9: cmp  al, 9
6aa9cb: ja   use_idm
6aa9cd: loop check_loop
6aa9cf: jmp  0x509c40            ; all 16 bytes are '0'..'9' -> tail-call original memcpy

use_idm:
6aa9d4: push edi
6aa9d5: push esi
6aa9d6: mov  edi, [esp+0x0c]     ; dst = this+0x40
6aa9da: lea  esi, [edx-8]        ; esi = resp[0..7] (8-byte IDm)
6aa9dd: push 8
6aa9df: pop  ecx
hex_loop:
6aa9e0: lodsb
6aa9e1: mov  ah, al
6aa9e3: shr  al, 4
6aa9e6: cmp  al, 10
6aa9e8: sbb  al, 0x69
6aa9ea: das                      ; nibble 0..15 -> '0'..'9','A'..'F'
6aa9eb: stosb
6aa9ec: mov  al, ah
6aa9ee: and  al, 0x0f
6aa9f0: cmp  al, 10
6aa9f2: sbb  al, 0x69
6aa9f4: das
6aa9f5: stosb
6aa9f6: loop hex_loop
6aa9f8: pop  esi
6aa9f9: pop  edi
6aa9fa: ret
```

---

## `online-unlock` (`v6 → v7`)

When NESYS is **online**, two additional gates hide songs even with `v6` and `bemanipatcher` applied:

| File Offset | VA | Original | Patched | Purpose |
|---|---|---|---|---|
| `0x256AB5` | `0x6576B5` | `0F 85 70 04 00 00` | `90 90 90 90 90 90` | Remove `OVERSEA` region song filter |
| `0x256BCA` | `0x6577CA` | `75 4D` | `90 90` | Unlock online card/key-locked songs |

Site `0x256AEE` is intentionally left intact so tutorial IDs `{120, 950, 951, 952}` stay hidden.
