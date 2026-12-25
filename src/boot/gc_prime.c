/*
 * gc_prime.c - Native Windows XP (x86) zero-CRT dongle priming launcher
 * for Taito Type X Zero / Groove Coaster (Option B).
 *
 * Ports the real-dongle initialization sequence from ttx0/gamecrypt:
 *   - Pre:     BIOS/MBR preamble (bus reset, sense node 0x80, MBR auth)
 *   - Phase 0: ZEROBoot 4-phase dongle handshake -> launcher_key
 *   - Phase 1: Decrypt intermediate EXE in memory -> extract dongle config
 *   - Phase 2: Intermediate EXE 4-phase dongle handshake -> AppKey
 *
 * Also performs an optional SNTP (UDP/123) time sync after priming and
 * before launching D:\gc-server\gc_server.exe and Z:\GC\game.exe.
 *
 * Closes COM1 cleanly and launches Z:\GC\game.exe (even if priming fails,
 * unless --no-launch is passed). Logs to D:\gc-prime.log by default.
 *
 * Scope: Only primes the real hardware dongle on COM1 using the existing
 * gamecrypt Pre/Phase-0/Phase-1/Phase-2 sequence. Does not implement,
 * reverse, or replay the runtime 0x80-0x9f security protocol or patch
 * game.exe.
 *
 * Build (MSVC 2022 x86, zero CRT, XP subsystem 5.01):
 *   cl /nologo /O2 /GS- /Zl /W3 gc_prime.c /Fe:boot.exe ^
 *      /link /NODEFAULTLIB /SUBSYSTEM:CONSOLE,5.01 /ENTRY:mainCRTStartup ^
 *      kernel32.lib ws2_32.lib advapi32.lib
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WINSOCK_DEPRECATED_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#endif
#include <winsock2.h>
#include <windows.h>

typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;

/* ── Zero-CRT intrinsics & helpers ──────────────────────────────────────── */

#pragma function(memcpy, memset)

void * __cdecl memcpy(void *dst, const void *src, size_t n) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void * __cdecl memset(void *dst, int val, size_t n) {
    u8 *d = (u8 *)dst;
    u8 v = (u8)val;
    while (n--) *d++ = v;
    return dst;
}

static int mem_eq(const void *a, const void *b, size_t n) {
    const u8 *pa = (const u8 *)a;
    const u8 *pb = (const u8 *)b;
    while (n--) {
        if (*pa++ != *pb++) return 0;
    }
    return 1;
}

static u16 rd_u16_le(const u8 *p) {
    return (u16)p[0] | ((u16)p[1] << 8);
}

static void wr_u16_le(u8 *p, u16 v) {
    p[0] = (u8)(v & 0xFF);
    p[1] = (u8)((v >> 8) & 0xFF);
}

static u32 rd_u32_le(const u8 *p) {
    return (u32)p[0]
         | ((u32)p[1] << 8)
         | ((u32)p[2] << 16)
         | ((u32)p[3] << 24);
}

static void wr_u32_le(u8 *p, u32 v) {
    p[0] = (u8)(v & 0xFF);
    p[1] = (u8)((v >> 8) & 0xFF);
    p[2] = (u8)((v >> 16) & 0xFF);
    p[3] = (u8)((v >> 24) & 0xFF);
}

/* ── Minimal string / formatting helpers ────────────────────────────────── */

static int str_len(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

static void str_copy(char *dst, int cap, const char *src) {
    int i = 0;
    if (cap <= 0) return;
    while (src[i] && i < cap - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static void str_cat(char *dst, int cap, const char *src) {
    int len = str_len(dst);
    int i = 0;
    while (src[i] && len + i < cap - 1) {
        dst[len + i] = src[i];
        i++;
    }
    dst[len + i] = '\0';
}

static char ch_lower(char c) {
    if (c >= 'A' && c <= 'Z') return (char)(c + 32);
    return c;
}

static int str_eq_i(const char *a, const char *b) {
    while (*a && *b) {
        if (ch_lower(*a) != ch_lower(*b)) return 0;
        a++; b++;
    }
    return (*a == *b);
}

typedef struct {
    char *buf;
    int cap;
    int pos;
} StrBuf;

static void sb_init(StrBuf *sb, char *buf, int cap) {
    sb->buf = buf;
    sb->cap = cap;
    sb->pos = 0;
    if (cap > 0) buf[0] = '\0';
}

static void sb_ch(StrBuf *sb, char c) {
    if (sb->pos < sb->cap - 1) {
        sb->buf[sb->pos++] = c;
        sb->buf[sb->pos] = '\0';
    }
}

static void sb_str(StrBuf *sb, const char *s) {
    while (*s) sb_ch(sb, *s++);
}

static void sb_hex_byte(StrBuf *sb, u8 b) {
    static const char hex[] = "0123456789abcdef";
    sb_ch(sb, hex[(b >> 4) & 0xF]);
    sb_ch(sb, hex[b & 0xF]);
}

static void sb_hex(StrBuf *sb, const u8 *data, int n, int spaced) {
    int i;
    for (i = 0; i < n; i++) {
        if (spaced && i > 0) sb_ch(sb, ' ');
        sb_hex_byte(sb, data[i]);
    }
}

static void sb_hex_u32(StrBuf *sb, u32 v, int width) {
    static const char hex[] = "0123456789abcdef";
    int i;
    for (i = width - 1; i >= 0; i--) {
        sb_ch(sb, hex[(v >> (i * 4)) & 0xF]);
    }
}

static void sb_dec_u32(StrBuf *sb, u32 v, int min_width, char pad) {
    char tmp[16];
    int n = 0;
    if (v == 0) {
        tmp[n++] = '0';
    } else {
        while (v > 0 && n < 16) {
            u32 q = v / 10u;
            u32 r = v - q * 10u;
            tmp[n++] = (char)('0' + r);
            v = q;
        }
    }
    while (n < min_width) {
        sb_ch(sb, pad);
        min_width--;
    }
    while (n > 0) sb_ch(sb, tmp[--n]);
}

static void format_guid(char out[32], const u8 raw[14]) {
    /* XXXXXXXX-XXXX-XXXX-XXXXXXXXXXXX (lowercase hex, 28 hex + 3 dashes + NUL) */
    StrBuf sb;
    sb_init(&sb, out, 32);
    sb_hex(&sb, raw + 0, 4, 0);
    sb_ch(&sb, '-');
    sb_hex(&sb, raw + 4, 2, 0);
    sb_ch(&sb, '-');
    sb_hex(&sb, raw + 6, 2, 0);
    sb_ch(&sb, '-');
    sb_hex(&sb, raw + 8, 6, 0);
}

/* ── Logging ────────────────────────────────────────────────────────────── */

static HANDLE g_log_handle = INVALID_HANDLE_VALUE;
static HANDLE g_stdout = INVALID_HANDLE_VALUE;

static void log_open(const char *path) {
    g_stdout = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!path || !path[0]) return;
    g_log_handle = CreateFileA(
        path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_log_handle != INVALID_HANDLE_VALUE) {
        SetFilePointer(g_log_handle, 0, NULL, FILE_END);
    }
}

static void log_close(void) {
    if (g_log_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_log_handle);
        g_log_handle = INVALID_HANDLE_VALUE;
    }
}

static void log_line_raw(const char *msg) {
    char line[512];
    StrBuf sb;
    SYSTEMTIME st;
    DWORD written = 0;

    GetLocalTime(&st);
    sb_init(&sb, line, sizeof(line));
    sb_ch(&sb, '[');
    sb_dec_u32(&sb, st.wYear, 4, '0'); sb_ch(&sb, '-');
    sb_dec_u32(&sb, st.wMonth, 2, '0'); sb_ch(&sb, '-');
    sb_dec_u32(&sb, st.wDay, 2, '0'); sb_ch(&sb, ' ');
    sb_dec_u32(&sb, st.wHour, 2, '0'); sb_ch(&sb, ':');
    sb_dec_u32(&sb, st.wMinute, 2, '0'); sb_ch(&sb, ':');
    sb_dec_u32(&sb, st.wSecond, 2, '0'); sb_ch(&sb, '.');
    sb_dec_u32(&sb, st.wMilliseconds, 3, '0');
    sb_str(&sb, "] ");
    sb_str(&sb, msg);
    sb_str(&sb, "\r\n");

    if (g_stdout != INVALID_HANDLE_VALUE && g_stdout != NULL) {
        WriteFile(g_stdout, line, (DWORD)sb.pos, &written, NULL);
    }
    if (g_log_handle != INVALID_HANDLE_VALUE) {
        WriteFile(g_log_handle, line, (DWORD)sb.pos, &written, NULL);
    }
}

static void log_kv_hex(const char *prefix, const u8 *data, int n) {
    char buf[384];
    StrBuf sb;
    sb_init(&sb, buf, sizeof(buf));
    sb_str(&sb, prefix);
    sb_hex(&sb, data, n, 0);
    log_line_raw(buf);
}

static void log_kv_str(const char *prefix, const char *val) {
    char buf[384];
    StrBuf sb;
    sb_init(&sb, buf, sizeof(buf));
    sb_str(&sb, prefix);
    sb_str(&sb, val);
    log_line_raw(buf);
}

static void log_kv_u32(const char *prefix, u32 val) {
    char buf[192];
    StrBuf sb;
    sb_init(&sb, buf, sizeof(buf));
    sb_str(&sb, prefix);
    sb_dec_u32(&sb, val, 1, '0');
    log_line_raw(buf);
}

/* ── RFC 1321 MD5 ───────────────────────────────────────────────────────── */

typedef struct {
    u32 state[4];
    u32 count[2]; /* bits, low and high 32-bit words (no 64-bit math) */
    u8  buffer[64];
} MD5Ctx;

#define MD5_ROTL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static void md5_transform(u32 state[4], const u8 block[64]) {
    static const u32 K[64] = {
        0xd76aa478u,0xe8c7b756u,0x242070dbu,0xc1bdceeeu,0xf57c0fafu,0x4787c62au,0xa8304613u,0xfd469501u,
        0x698098d8u,0x8b44f7afu,0xffff5bb1u,0x895cd7beu,0x6b901122u,0xfd987193u,0xa679438eu,0x49b40821u,
        0xf61e2562u,0xc040b340u,0x265e5a51u,0xe9b6c7aau,0xd62f105du,0x02441453u,0xd8a1e681u,0xe7d3fbc8u,
        0x21e1cde6u,0xc33707d6u,0xf4d50d87u,0x455a14edu,0xa9e3e905u,0xfcefa3f8u,0x676f02d9u,0x8d2a4c8au,
        0xfffa3942u,0x8771f681u,0x6d9d6122u,0xfde5380cu,0xa4beea44u,0x4bdecfa9u,0xf6bb4b60u,0xbebfbc70u,
        0x289b7ec6u,0xeaa127fau,0xd4ef3085u,0x04881d05u,0xd9d4d039u,0xe6db99e5u,0x1fa27cf8u,0xc4ac5665u,
        0xf4292244u,0x432aff97u,0xab9423a7u,0xfc93a039u,0x655b59c3u,0x8f0ccc92u,0xffeff47du,0x85845dd1u,
        0x6fa87e4fu,0xfe2ce6e0u,0xa3014314u,0x4e0811a1u,0xf7537e82u,0xbd3af235u,0x2ad7d2bbu,0xeb86d391u
    };
    static const u8 S[64] = {
        7,12,17,22, 7,12,17,22, 7,12,17,22, 7,12,17,22,
        5, 9,14,20, 5, 9,14,20, 5, 9,14,20, 5, 9,14,20,
        4,11,16,23, 4,11,16,23, 4,11,16,23, 4,11,16,23,
        6,10,15,21, 6,10,15,21, 6,10,15,21, 6,10,15,21
    };
    u32 M[16];
    u32 a = state[0], b = state[1], c = state[2], d = state[3];
    u32 i;

    for (i = 0; i < 16; i++) {
        M[i] = rd_u32_le(block + i * 4);
    }
    for (i = 0; i < 64; i++) {
        u32 f, g, tmp;
        if (i < 16) {
            f = (b & c) | ((~b) & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | ((~d) & c);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | (~d));
            g = (7 * i) & 15;
        }
        tmp = d;
        d = c;
        c = b;
        b = b + MD5_ROTL(a + f + K[i] + M[g], S[i]);
        a = tmp;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

static void md5_init(MD5Ctx *ctx) {
    ctx->count[0] = 0;
    ctx->count[1] = 0;
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xefcdab89u;
    ctx->state[2] = 0x98badcfeu;
    ctx->state[3] = 0x10325476u;
}

static void md5_update(MD5Ctx *ctx, const u8 *in, u32 len) {
    u32 idx = (ctx->count[0] >> 3) & 63u;
    u32 bits_lo = len << 3;
    u32 bits_hi = len >> 29;
    u32 part_len = 64u - idx;
    u32 i = 0;

    ctx->count[0] += bits_lo;
    if (ctx->count[0] < bits_lo) ctx->count[1]++;
    ctx->count[1] += bits_hi;

    if (len >= part_len) {
        memcpy(ctx->buffer + idx, in, part_len);
        md5_transform(ctx->state, ctx->buffer);
        for (i = part_len; i + 63u < len; i += 64u) {
            md5_transform(ctx->state, in + i);
        }
        idx = 0;
    }
    if (i < len) {
        memcpy(ctx->buffer + idx, in + i, len - i);
    }
}

static void md5_final(MD5Ctx *ctx, u8 digest[16]) {
    u8 bits[8];
    u8 pad[64];
    u32 idx, pad_len;

    memset(pad, 0, sizeof(pad));
    pad[0] = 0x80;
    wr_u32_le(bits, ctx->count[0]);
    wr_u32_le(bits + 4, ctx->count[1]);

    idx = (ctx->count[0] >> 3) & 63u;
    pad_len = (idx < 56u) ? (56u - idx) : (120u - idx);
    md5_update(ctx, pad, pad_len);
    md5_update(ctx, bits, 8);

    wr_u32_le(digest + 0, ctx->state[0]);
    wr_u32_le(digest + 4, ctx->state[1]);
    wr_u32_le(digest + 8, ctx->state[2]);
    wr_u32_le(digest + 12, ctx->state[3]);
}

static void md5_hash(const u8 *data, u32 len, u8 digest[16]) {
    MD5Ctx ctx;
    md5_init(&ctx);
    md5_update(&ctx, data, len);
    md5_final(&ctx, digest);
}

/* ── RC4(MD5(key_material)) (matches gamecrypt/rc4.py) ──────────────────── */

static void rc4_decrypt_buf(const u8 *key_material, u32 key_len,
                            const u8 *in_data, u8 *out_data, u32 data_len) {
    u8 key[16];
    u8 S[256];
    u32 i, j, k;

    md5_hash(key_material, key_len, key);
    for (i = 0; i < 256; i++) S[i] = (u8)i;
    j = 0;
    for (i = 0; i < 256; i++) {
        u8 tmp;
        j = (j + S[i] + key[i & 15u]) & 0xFFu;
        tmp = S[i]; S[i] = S[j]; S[j] = tmp;
    }
    i = 0; j = 0;
    for (k = 0; k < data_len; k++) {
        u8 tmp;
        i = (i + 1u) & 0xFFu;
        j = (j + S[i]) & 0xFFu;
        tmp = S[i]; S[i] = S[j]; S[j] = tmp;
        out_data[k] = (u8)(in_data[k] ^ S[(S[i] + S[j]) & 0xFFu]);
    }
}

/* ── Variant A / B / C LCG encoding (matches gamecrypt/encoding.py) ─────── */

static u32 g_rng_state = 0x13579BDFu;

static void rng_seed(void) {
    FILETIME ft;
    u32 tick = GetTickCount();
    GetSystemTimeAsFileTime(&ft);
    g_rng_state = tick ^ ft.dwLowDateTime ^ (ft.dwHighDateTime << 7);
    if (g_rng_state == 0) g_rng_state = 0xA5A55A5Au;
}

static u8 rng_byte(void) {
    g_rng_state = g_rng_state * 1664525u + 1013904223u;
    return (u8)((g_rng_state >> 24) & 0xFFu);
}

static void fill_random(u8 *buf, int n) {
    int i;
    for (i = 0; i < n; i++) buf[i] = rng_byte();
}

static u16 lcg_a(u32 *state) {
    *state = 47261u * (*state) + 1969u;
    return (u16)((*state >> 13) & 0xFFFFu);
}

static u16 lcg_b(u32 *state) {
    *state = 125637u * (*state) + 1963u;
    return (u16)((*state >> 13) & 0xFFFFu);
}

static u16 lcg_c(u32 *state) {
    *state = 8877u * (*state) + 6543u;
    return (u16)((*state >> 11) & 0xFFFFu);
}

static u16 seed_from_time(void) {
    FILETIME ft;
    u32 tick = GetTickCount();
    /* Approximate unix time low/high mix without 64-bit div */
    GetSystemTimeAsFileTime(&ft);
    return (u16)((ft.dwHighDateTime ^ ft.dwLowDateTime ^ tick) & 0xFFFFu);
}

static u16 pick_seed_a(void) {
    u32 state = seed_from_time();
    (void)lcg_a(&state);
    for (;;) {
        u16 cand = lcg_a(&state);
        if (((cand >> 8) >> 3) & 0xFu) return cand;
    }
}

static u16 pick_seed_b(void) {
    u32 state = seed_from_time();
    (void)lcg_b(&state);
    for (;;) {
        u16 cand = lcg_b(&state);
        if (((cand >> 8) >> 2) & 0xFu) return cand;
    }
}

static u16 pick_seed_c(void) {
    u32 state = seed_from_time();
    (void)lcg_c(&state);
    for (;;) {
        u16 cand = lcg_c(&state);
        if (((cand >> 8) >> 1) & 0xFu) return cand;
    }
}

static void encode_variant_a(u8 out[32], const u8 key[16], const u8 chain[16],
                             int use_seed, u16 seed_in, const u8 *filler) {
    u16 seed;
    u8 low, high;
    int base, sel, i;
    u32 state;

    if (filler) memcpy(out, filler, 32);
    else fill_random(out, 32);

    seed = use_seed ? seed_in : pick_seed_a();
    low = (u8)(seed & 0xFFu);
    high = (u8)(seed >> 8);
    base = ((low >> 1) & 0xE) + 2;
    sel = (high >> 3) & 0xF;

    wr_u16_le(out, seed);
    for (i = 0; i < 16; i++) {
        out[base + (sel ^ i)] = (u8)(chain[i] ^ key[i]);
    }
    state = seed;
    (void)lcg_a(&state);
    for (i = 1; i < 16; i++) {
        u16 mask = lcg_a(&state);
        wr_u16_le(out + i * 2, (u16)(rd_u16_le(out + i * 2) ^ mask));
    }
    wr_u16_le(out, (u16)(~rd_u16_le(out)));
}

static void decode_variant_a(u8 out[16], const u8 enc[32], const u8 chain[16]) {
    u8 data[32];
    u16 seed;
    u32 state;
    u8 low, high;
    int base, sel, i;

    memcpy(data, enc, 32);
    wr_u16_le(data, (u16)(~rd_u16_le(data)));
    seed = rd_u16_le(data);
    state = seed;
    (void)lcg_a(&state);
    for (i = 1; i < 16; i++) {
        u16 mask = lcg_a(&state);
        wr_u16_le(data + i * 2, (u16)(rd_u16_le(data + i * 2) ^ mask));
    }
    low = data[0];
    high = data[1];
    base = ((low >> 1) & 0xE) + 2;
    sel = (high >> 3) & 0xF;
    for (i = 0; i < 16; i++) {
        out[i] = (u8)(chain[i] ^ data[base + (sel ^ i)]);
    }
}

static void encode_variant_b(u8 out[32], const u8 key[16], const u8 chain[16],
                             int use_seed, u16 seed_in, const u8 *filler) {
    u16 seed, combined;
    u8 low, high;
    int base, sel, i;
    u32 state;

    if (filler) memcpy(out, filler, 32);
    else fill_random(out, 32);

    seed = use_seed ? seed_in : pick_seed_b();
    low = (u8)(seed & 0xFFu);
    high = (u8)(seed >> 8);
    base = ((low >> 3) & 0xE) + 2;
    sel = (high >> 2) & 0xF;

    wr_u16_le(out, seed);
    for (i = 0; i < 16; i++) {
        out[base + (sel ^ i)] = (u8)(chain[i] ^ key[i]);
    }
    state = seed;
    (void)lcg_b(&state);
    for (i = 1; i < 16; i++) {
        u16 mask = lcg_b(&state);
        wr_u16_le(out + i * 2, (u16)(rd_u16_le(out + i * 2) ^ mask));
    }
    combined = rd_u16_le(out);
    for (i = 1; i < 16; i++) {
        combined ^= rd_u16_le(out + i * 2);
    }
    wr_u16_le(out, combined);
}

static void decode_variant_b(u8 out[16], const u8 enc[32], const u8 chain[16]) {
    u8 data[32];
    u16 seed;
    u32 state;
    u8 low, high;
    int base, sel, i;

    memcpy(data, enc, 32);
    seed = rd_u16_le(data);
    for (i = 1; i < 16; i++) {
        seed ^= rd_u16_le(data + i * 2);
    }
    wr_u16_le(data, seed);
    state = seed;
    (void)lcg_b(&state);
    for (i = 1; i < 16; i++) {
        u16 mask = lcg_b(&state);
        wr_u16_le(data + i * 2, (u16)(rd_u16_le(data + i * 2) ^ mask));
    }
    low = data[0];
    high = data[1];
    base = ((low >> 3) & 0xE) + 2;
    sel = (high >> 2) & 0xF;
    for (i = 0; i < 16; i++) {
        out[i] = (u8)(chain[i] ^ data[base + (sel ^ i)]);
    }
}

static void encode_variant_c(u8 out[32], const u8 key[16], const u8 chain[16],
                             int use_seed, u16 seed_in, const u8 *filler) {
    u16 seed;
    u32 state;
    u8 low, high;
    int base, sel, i, k;

    if (filler) {
        memcpy(out, filler, 32);
    } else {
        for (i = 0; i < 16; i++) {
            u16 w = (u16)(((u16)rng_byte() | ((u16)rng_byte() << 8)) & 0x7FFFu);
            wr_u16_le(out + i * 2, w);
        }
    }

    seed = use_seed ? seed_in : pick_seed_c();
    /* Matches encoding.py double-step seed derivation */
    state = seed;
    (void)lcg_c(&state);
    for (;;) {
        u16 cand = lcg_c(&state);
        u8 ch = (u8)(cand >> 8);
        if ((ch >> 1) & 0xFu) {
            seed = cand;
            break;
        }
    }

    low = (u8)(seed & 0xFFu);
    high = (u8)(seed >> 8);
    base = ((low >> 4) & 0xE) + 2;
    sel = (high >> 1) & 0xF;

    for (i = 0; i < 16; i++) {
        out[base + (sel ^ i)] = (u8)(chain[i] ^ key[i]);
    }
    wr_u16_le(out, seed);

    state = seed;
    (void)lcg_c(&state);
    for (k = 1; k < 16; k++) {
        u16 mask = lcg_c(&state);
        u16 wk = (u16)(rd_u16_le(out + k * 2) ^ mask);
        u16 wk_mod = ((wk >> k) & 1u) ? (u16)(~wk) : wk;
        u16 combined = (u16)(rd_u16_le(out) ^ wk_mod);
        wr_u16_le(out + k * 2, wk);
        wr_u16_le(out, combined);
    }
}

static void decode_variant_c(u8 out[16], const u8 enc[32], const u8 chain[16]) {
    u8 data[32];
    u16 seed;
    u32 state;
    u8 low, high;
    int base, sel, i, k;

    memcpy(data, enc, 32);
    for (k = 1; k < 16; k++) {
        u16 wk = rd_u16_le(data + k * 2);
        u16 wk_mod = ((wk >> k) & 1u) ? (u16)(~wk) : wk;
        u16 combined = (u16)(rd_u16_le(data) ^ wk_mod);
        wr_u16_le(data, combined);
    }
    seed = rd_u16_le(data);
    state = seed;
    (void)lcg_c(&state);
    for (k = 1; k < 16; k++) {
        u16 mask = lcg_c(&state);
        wr_u16_le(data + k * 2, (u16)(rd_u16_le(data + k * 2) ^ mask));
    }
    low = data[0];
    high = data[1];
    base = ((low >> 4) & 0xE) + 2;
    sel = (high >> 1) & 0xF;
    for (i = 0; i < 16; i++) {
        out[i] = (u8)(chain[i] ^ data[base + (sel ^ i)]);
    }
}

/* ── PE32 RVA Reader (matches gamecrypt/extract.py) ─────────────────────── */

#define ZEROBOOT_RVA_INTERMEDIATE_GUID   0x201A8u
#define ZEROBOOT_RVA_KEY_MATERIAL        0x201C8u
#define ZEROBOOT_RVA_HOST_SECDATA_GUID   0x201D8u

#define INTERMEDIATE_RVA_GAME_ASSET_GUID    0x4539Cu
#define INTERMEDIATE_RVA_KEY_MATERIAL       0x453CCu
#define INTERMEDIATE_RVA_DONGLE_CONFIG_GUID 0x45438u

static int pe_read_rva(const u8 *pe, u32 pe_len, u32 rva, u8 *out, u32 n) {
    u32 pe_off, file_hdr, opt_hdr, num_sec, size_opt, sec_off, i;
    u16 magic;

    if (pe_len < 0x40 || pe[0] != 'M' || pe[1] != 'Z') return 0;
    pe_off = rd_u32_le(pe + 0x3C);
    if (pe_off + 26u > pe_len) return 0;
    if (pe[pe_off] != 'P' || pe[pe_off + 1] != 'E' ||
        pe[pe_off + 2] != 0 || pe[pe_off + 3] != 0) return 0;

    file_hdr = pe_off + 4u;
    num_sec = rd_u16_le(pe + file_hdr + 2u);
    size_opt = rd_u16_le(pe + file_hdr + 16u);
    opt_hdr = file_hdr + 20u;
    if (opt_hdr + size_opt > pe_len) return 0;
    magic = rd_u16_le(pe + opt_hdr);
    if (magic != 0x010Bu) return 0; /* PE32 */

    sec_off = opt_hdr + size_opt;
    for (i = 0; i < num_sec; i++) {
        u32 so = sec_off + i * 40u;
        u32 vsize, vaddr, rsize, roff;
        if (so + 40u > pe_len) return 0;
        vsize = rd_u32_le(pe + so + 8u);
        vaddr = rd_u32_le(pe + so + 12u);
        rsize = rd_u32_le(pe + so + 16u);
        roff  = rd_u32_le(pe + so + 20u);
        if (rva >= vaddr && rva < vaddr + vsize) {
            u32 delta = rva - vaddr;
            if (delta < rsize && roff + delta + n <= pe_len) {
                memcpy(out, pe + roff + delta, n);
                return 1;
            }
            return 0;
        }
    }
    return 0;
}

static void build_path(char out[MAX_PATH], const char *base_dir, const char *rel) {
    int len;
    str_copy(out, MAX_PATH, base_dir);
    len = str_len(out);
    if (len > 0 && out[len - 1] != '\\' && out[len - 1] != '/') {
        str_cat(out, MAX_PATH, "\\");
    }
    str_cat(out, MAX_PATH, rel);
}

static u8 *read_entire_file(const char *path, u32 *out_len) {
    HANDLE h;
    DWORD sz, got = 0;
    u8 *buf;

    *out_len = 0;
    h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE || sz == 0 || sz > 32u * 1024u * 1024u) {
        CloseHandle(h);
        return NULL;
    }
    buf = (u8 *)VirtualAlloc(NULL, sz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) {
        CloseHandle(h);
        return NULL;
    }
    if (!ReadFile(h, buf, sz, &got, NULL) || got != sz) {
        VirtualFree(buf, 0, MEM_RELEASE);
        CloseHandle(h);
        return NULL;
    }
    CloseHandle(h);
    *out_len = sz;
    return buf;
}

/* ── JVS framing (matches gamecrypt/jvs.py) ─────────────────────────────── */

#define JVS_SYNC 0xE0u
#define JVS_MARK 0xD0u

static int encode_jvs_frame(u8 node, const u8 *payload, int plen,
                            u8 *wire, int wire_cap) {
    u8 logical[128];
    u8 cksum = 0;
    int i, llen, pos = 0;

    if (plen < 0 || plen + 3 > (int)sizeof(logical) || wire_cap < 4) return -1;
    logical[0] = node;
    logical[1] = (u8)(plen + 1);
    for (i = 0; i < plen; i++) logical[2 + i] = payload[i];
    llen = 2 + plen;
    for (i = 0; i < llen; i++) cksum = (u8)(cksum + logical[i]);
    logical[llen++] = cksum;

    wire[pos++] = JVS_SYNC;
    for (i = 0; i < llen; i++) {
        u8 b = logical[i];
        if (b == JVS_SYNC || b == JVS_MARK) {
            if (pos + 2 > wire_cap) return -1;
            wire[pos++] = JVS_MARK;
            wire[pos++] = (u8)(b - 1u);
        } else {
            if (pos + 1 > wire_cap) return -1;
            wire[pos++] = b;
        }
    }
    return pos;
}

typedef struct {
    int collecting;
    int escaped;
    int len;
    u32 cksum_failures;
    u8  decoded[260];
} JvsParser;

static void jvs_parser_reset(JvsParser *p) {
    p->collecting = 0;
    p->escaped = 0;
    p->len = 0;
}

static void jvs_parser_init(JvsParser *p) {
    p->cksum_failures = 0;
    jvs_parser_reset(p);
}

/* Returns 1 when a valid frame is emitted into out_node / out_payload / *out_plen */
static int jvs_parser_feed_byte(JvsParser *p, u8 b,
                                u8 *out_node, u8 *out_payload, int out_cap, int *out_plen) {
    if (b == 0x00u && !p->collecting) return 0;
    if (b == JVS_SYNC) {
        p->collecting = 1;
        p->escaped = 0;
        p->len = 0;
        return 0;
    }
    if (!p->collecting) return 0;
    if (b == JVS_MARK) {
        p->escaped = 1;
        return 0;
    }
    {
        u8 logical = p->escaped ? (u8)(b + 1u) : b;
        p->escaped = 0;
        if (p->len >= (int)sizeof(p->decoded)) {
            jvs_parser_reset(p);
            return 0;
        }
        p->decoded[p->len++] = logical;
    }
    if (p->len < 2) return 0;
    {
        int expected = 2 + (int)p->decoded[1];
        if (expected < 3 || expected > (int)sizeof(p->decoded)) {
            jvs_parser_reset(p);
            return 0;
        }
        if (p->len < expected) return 0;
        if (p->len == expected) {
            u8 sum = 0;
            int i;
            for (i = 0; i < expected - 1; i++) sum = (u8)(sum + p->decoded[i]);
            if (sum == p->decoded[expected - 1]) {
                int plen = expected - 3;
                if (plen <= out_cap) {
                    *out_node = p->decoded[0];
                    memcpy(out_payload, p->decoded + 2, (size_t)plen);
                    *out_plen = plen;
                    jvs_parser_reset(p);
                    return 1;
                }
            } else {
                p->cksum_failures++;
            }
        }
        jvs_parser_reset(p);
        return 0;
    }
}

/* ── Win32 Serial / JVS Link (matches gamecrypt/link.py) ────────────────── */

static HANDLE serial_open(const char *port_name) {
    char dev[64];
    HANDLE h;
    DCB dcb;
    COMMTIMEOUTS to;

    str_copy(dev, sizeof(dev), "\\\\.\\");
    str_cat(dev, sizeof(dev), port_name);

    h = CreateFileA(dev, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                    OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;

    memset(&dcb, 0, sizeof(dcb));
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(h, &dcb)) {
        CloseHandle(h);
        return INVALID_HANDLE_VALUE;
    }
    dcb.BaudRate = 115200;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = 1;
    dcb.fParity = 0;
    dcb.fOutxCtsFlow = 0;
    dcb.fOutxDsrFlow = 0;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fDsrSensitivity = 0;
    dcb.fTXContinueOnXoff = 0;
    dcb.fOutX = 0;
    dcb.fInX = 0;
    dcb.fErrorChar = 0;
    dcb.fNull = 0;
    dcb.fRtsControl = RTS_CONTROL_DISABLE;
    dcb.fAbortOnError = 0;
    if (!SetCommState(h, &dcb)) {
        CloseHandle(h);
        return INVALID_HANDLE_VALUE;
    }

    memset(&to, 0, sizeof(to));
    to.ReadIntervalTimeout = 10;
    to.ReadTotalTimeoutMultiplier = 0;
    to.ReadTotalTimeoutConstant = 20;
    to.WriteTotalTimeoutMultiplier = 0;
    to.WriteTotalTimeoutConstant = 1000;
    if (!SetCommTimeouts(h, &to)) {
        CloseHandle(h);
        return INVALID_HANDLE_VALUE;
    }

    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return h;
}

static void serial_drain(HANDLE h, u32 duration_ms) {
    u8 buf[256];
    DWORD got = 0;
    u32 start = GetTickCount();
    while ((u32)(GetTickCount() - start) < duration_ms) {
        if (!ReadFile(h, buf, sizeof(buf), &got, NULL) || got == 0) break;
    }
}

static int jvs_send_raw(HANDLE h, const u8 *wire, int wlen, u32 timeout_ms,
                        u8 *out_node, u8 *out_payload, int out_cap, int *out_plen) {
    DWORD written = 0, got = 0;
    u8 rx[256];
    JvsParser parser;
    u32 start;

    jvs_parser_init(&parser);
    if (!WriteFile(h, wire, (DWORD)wlen, &written, NULL) || (int)written != wlen) {
        return 0;
    }
    FlushFileBuffers(h);

    start = GetTickCount();
    while ((u32)(GetTickCount() - start) < timeout_ms) {
        if (ReadFile(h, rx, sizeof(rx), &got, NULL) && got > 0) {
            DWORD i;
            for (i = 0; i < got; i++) {
                if (jvs_parser_feed_byte(&parser, rx[i], out_node, out_payload, out_cap, out_plen)) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int jvs_exchange(HANDLE h, u8 node, const u8 *payload, int plen,
                        const char *label, u32 timeout_ms,
                        u8 *out_payload, int out_cap, int *out_plen) {
    u8 wire[128];
    int wlen;
    int failures = 0;
    JvsParser parser;

    wlen = encode_jvs_frame(node, payload, plen, wire, sizeof(wire));
    if (wlen <= 0) {
        log_kv_str("ERROR: encode_jvs_frame failed for ", label);
        return 0;
    }
    jvs_parser_init(&parser);

    while (failures <= 5) {
        DWORD written = 0, got = 0;
        u8 rx[256];
        u32 start;
        int retry_now = 0;

        if (!WriteFile(h, wire, (DWORD)wlen, &written, NULL) || (int)written != wlen) {
            log_kv_str("ERROR: WriteFile failed for ", label);
            failures++;
            continue;
        }
        start = GetTickCount();
        while ((u32)(GetTickCount() - start) < timeout_ms) {
            if (!ReadFile(h, rx, sizeof(rx), &got, NULL) || got == 0) {
                Sleep(5);
                continue;
            }
            {
                DWORD i;
                for (i = 0; i < got; i++) {
                    u8 rnode = 0;
                    if (jvs_parser_feed_byte(&parser, rx[i], &rnode, out_payload, out_cap, out_plen)) {
                        if (*out_plen > 0) {
                            u8 s = out_payload[0];
                            if (s == 3u) {
                                failures++;
                                retry_now = 1;
                                break;
                            }
                            if (s == 1u || s == 2u || s == 4u) {
                                return 1;
                            }
                        }
                    }
                }
            }
            if (retry_now) break;
        }
        if (!retry_now) failures++;
    }
    log_kv_str("ERROR: timeout waiting for reply on ", label);
    return 0;
}

/* ── Priming Sequence (Pre + Phase 0 + Phase 1 + Phase 2) ───────────────── */

static int run_priming(const char *base_dir, const char *port_name, int skip_preamble) {
    static const u8 BIOS_BUS_RESET[5] = { 0xE0, 0x00, 0x02, 0xFF, 0x01 };
    static const u8 BIOS_SENSE_80[5]  = { 0xE0, 0x80, 0x02, 0xFE, 0x80 };
    /* Captured from real working cabinet boot (decoded.txt line 5) */
    static const u8 MBR_AUTH_FRAME[21] = {
        0xE0, 0x80, 0x12, 0xFF,
        0x72, 0x9D, 0x1C, 0xA9, 0x55, 0xDC, 0x1B, 0x33,
        0xE2, 0x69, 0xE6, 0x0D, 0x13, 0xB1, 0xC2, 0x02,
        0xAA
    };
    static const u8 ZERO16[16] = { 0 };

    char path[MAX_PATH];
    char guid_str[32];
    u8 *zb_buf = NULL, *im_enc = NULL, *im_dec = NULL, *dc_enc = NULL, *hs_enc = NULL;
    u32 zb_len = 0, im_len = 0, dc_len = 0, hs_len = 0;

    u8 im_guid[14], zb_key[14], hs_guid[14];
    u8 hs_plain[64];
    u8 ga_guid[14], im_key[14], dc_guid[14];
    u8 dc_plain[64];

    HANDLE hCom = INVALID_HANDLE_VALUE;
    u8 req[64], resp[256];
    u8 rnode = 0;
    int rlen = 0, ok = 0, attempt;
    u8 hc[16], dp[16], dc[16], lk[16];
    u8 dc1[16], dc2[16], ak1[16], ak2[16];
    u8 appkey[32];

    rng_seed();

    log_kv_str("base_dir=", base_dir);
    log_kv_str("port=", port_name);

    /* Step 0: Extract config from ZEROBoot.exe */
    build_path(path, base_dir, "ZEROBoot.exe");
    zb_buf = read_entire_file(path, &zb_len);
    if (!zb_buf) {
        log_kv_str("ERROR: cannot read ", path);
        goto cleanup;
    }
    if (!pe_read_rva(zb_buf, zb_len, ZEROBOOT_RVA_INTERMEDIATE_GUID, im_guid, 14) ||
        !pe_read_rva(zb_buf, zb_len, ZEROBOOT_RVA_KEY_MATERIAL, zb_key, 14) ||
        !pe_read_rva(zb_buf, zb_len, ZEROBOOT_RVA_HOST_SECDATA_GUID, hs_guid, 14)) {
        log_line_raw("ERROR: failed to read ZEROBoot.exe RVAs");
        goto cleanup;
    }
    VirtualFree(zb_buf, 0, MEM_RELEASE);
    zb_buf = NULL;

    format_guid(guid_str, im_guid);
    log_kv_str("intermediate_guid=", guid_str);
    format_guid(guid_str, hs_guid);
    log_kv_str("host_secdata_guid=", guid_str);

    /* Decrypt host secdata (64 bytes) */
    {
        char rel[64];
        str_copy(rel, sizeof(rel), "zero\\");
        str_cat(rel, sizeof(rel), guid_str);
        build_path(path, base_dir, rel);
    }
    hs_enc = read_entire_file(path, &hs_len);
    if (!hs_enc || hs_len != 64u) {
        log_kv_str("ERROR: bad/missing host secdata: ", path);
        goto cleanup;
    }
    rc4_decrypt_buf(zb_key, 14, hs_enc, hs_plain, 64);
    VirtualFree(hs_enc, 0, MEM_RELEASE);
    hs_enc = NULL;
    log_line_raw("host secdata decrypted OK (64 bytes)");

    /* Open COM port */
    hCom = serial_open(port_name);
    if (hCom == INVALID_HANDLE_VALUE) {
        log_kv_u32("ERROR: serial_open failed, GetLastError=", GetLastError());
        goto cleanup;
    }
    log_line_raw("serial port opened (115200 8N1)");

    /* Preamble: BIOS/MBR init */
    if (!skip_preamble) {
        log_line_raw("=== Preamble: BIOS/MBR Init ===");
        if (jvs_send_raw(hCom, BIOS_BUS_RESET, sizeof(BIOS_BUS_RESET), 2000,
                         &rnode, resp, sizeof(resp), &rlen) && rlen >= 2) {
            log_kv_hex("  bus reset ACK: ", resp, rlen < 4 ? rlen : 4);
        } else {
            log_line_raw("  WARNING: no bus reset ACK, continuing");
        }
        Sleep(500);
        serial_drain(hCom, 100);

        for (attempt = 0; attempt < 3; attempt++) {
            if (jvs_send_raw(hCom, BIOS_SENSE_80, sizeof(BIOS_SENSE_80), 2000,
                             &rnode, resp, sizeof(resp), &rlen) &&
                rlen >= 2 && resp[0] == 1 && resp[1] == 1) {
                log_kv_u32("  sense node 0x80 OK, len=", (u32)rlen);
                break;
            }
            if (attempt < 2) {
                log_line_raw("  sense node 0x80 retry...");
                Sleep(300);
                serial_drain(hCom, 100);
            }
        }
        if (attempt == 3) {
            log_line_raw("WARNING: BIOS sense node 0x80 no response (warm reboot? continuing to Phase 0)");
        } else {
            serial_drain(hCom, 100);

            for (attempt = 0; attempt < 3; attempt++) {
                if (jvs_send_raw(hCom, MBR_AUTH_FRAME, sizeof(MBR_AUTH_FRAME), 2000,
                                 &rnode, resp, sizeof(resp), &rlen) && rlen >= 1) {
                    log_kv_hex("  MBR auth OK: ", resp, rlen < 2 ? rlen : 2);
                    break;
                }
                if (attempt < 2) {
                    log_line_raw("  MBR auth retry...");
                    Sleep(300);
                    serial_drain(hCom, 100);
                }
            }
            if (attempt == 3) {
                log_line_raw("WARNING: MBR auth no response (continuing to Phase 0)");
            }
            serial_drain(hCom, 100);
        }
    }

    /* Phase 0: ZEROBoot 4-phase dongle handshake */
    log_line_raw("=== Phase 0: ZEROBoot Handshake ===");
    req[0] = 0x80;
    encode_variant_b(req + 1, hs_plain + 0, ZERO16, 0, 0, NULL);
    if (!jvs_exchange(hCom, 0x00, req, 33, "zb.p1", 1000, resp, sizeof(resp), &rlen) ||
        rlen < 34 || resp[0] != 1 || resp[1] != 1) {
        log_line_raw("ERROR: ZB-P1 failed");
        goto cleanup;
    }
    decode_variant_b(hc, resp + 2, ZERO16);
    log_line_raw("  ZB-P1 OK");

    req[0] = 0x81;
    memcpy(req + 1, hs_plain + 16, 32);
    if (!jvs_exchange(hCom, 0x00, req, 33, "zb.p2", 1000, resp, sizeof(resp), &rlen) ||
        rlen < 34 || resp[0] != 1 || resp[1] != 1) {
        log_line_raw("ERROR: ZB-P2 failed");
        goto cleanup;
    }
    decode_variant_b(dp, resp + 2, hc);
    log_line_raw("  ZB-P2 OK");

    req[0] = 0x80;
    encode_variant_a(req + 1, dp, ZERO16, 0, 0, NULL);
    if (!jvs_exchange(hCom, 0x80, req, 33, "zb.p3", 1000, resp, sizeof(resp), &rlen) ||
        rlen < 34 || resp[0] != 1 || resp[1] != 1) {
        log_line_raw("ERROR: ZB-P3 failed");
        goto cleanup;
    }
    decode_variant_a(dc, resp + 2, ZERO16);
    log_line_raw("  ZB-P3 OK");

    req[0] = 0x85;
    encode_variant_a(req + 1, hs_plain + 48, dc, 0, 0, NULL);
    if (!jvs_exchange(hCom, 0x80, req, 33, "zb.p4", 1000, resp, sizeof(resp), &rlen) ||
        rlen < 34 || resp[0] != 1 || resp[1] != 1) {
        log_line_raw("ERROR: ZB-P4 failed");
        goto cleanup;
    }
    decode_variant_a(lk, resp + 2, dc);
    log_line_raw("  ZB-P4 OK (launcher_key derived)");

    /* Phase 1: Decrypt intermediate EXE in memory & extract dongle config */
    log_line_raw("=== Phase 1: Decrypt Intermediate EXE ===");
    format_guid(guid_str, im_guid);
    {
        char rel[64];
        str_copy(rel, sizeof(rel), "zero\\");
        str_cat(rel, sizeof(rel), guid_str);
        build_path(path, base_dir, rel);
    }
    im_enc = read_entire_file(path, &im_len);
    if (!im_enc || im_len < 0x1000) {
        log_kv_str("ERROR: cannot read intermediate EXE: ", path);
        goto cleanup;
    }
    im_dec = (u8 *)VirtualAlloc(NULL, im_len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!im_dec) {
        log_line_raw("ERROR: VirtualAlloc failed for intermediate EXE");
        goto cleanup;
    }
    rc4_decrypt_buf(lk, 16, im_enc, im_dec, im_len);
    VirtualFree(im_enc, 0, MEM_RELEASE);
    im_enc = NULL;
    if (im_dec[0] != 'M' || im_dec[1] != 'Z') {
        log_line_raw("ERROR: intermediate EXE decrypt failed (bad MZ header)");
        goto cleanup;
    }
    log_kv_u32("  intermediate EXE decrypted OK, bytes=", im_len);

    if (!pe_read_rva(im_dec, im_len, INTERMEDIATE_RVA_GAME_ASSET_GUID, ga_guid, 14) ||
        !pe_read_rva(im_dec, im_len, INTERMEDIATE_RVA_KEY_MATERIAL, im_key, 14) ||
        !pe_read_rva(im_dec, im_len, INTERMEDIATE_RVA_DONGLE_CONFIG_GUID, dc_guid, 14)) {
        log_line_raw("ERROR: failed to read intermediate EXE RVAs");
        goto cleanup;
    }
    VirtualFree(im_dec, 0, MEM_RELEASE);
    im_dec = NULL;

    format_guid(guid_str, ga_guid);
    log_kv_str("  game_asset_guid=", guid_str);
    format_guid(guid_str, dc_guid);
    log_kv_str("  dongle_config_guid=", guid_str);

    {
        char rel[64];
        str_copy(rel, sizeof(rel), "zero\\");
        str_cat(rel, sizeof(rel), guid_str);
        build_path(path, base_dir, rel);
    }
    dc_enc = read_entire_file(path, &dc_len);
    if (!dc_enc || dc_len != 64u) {
        log_kv_str("ERROR: bad/missing dongle config: ", path);
        goto cleanup;
    }
    rc4_decrypt_buf(im_key, 14, dc_enc, dc_plain, 64);
    VirtualFree(dc_enc, 0, MEM_RELEASE);
    dc_enc = NULL;
    log_line_raw("  dongle config decrypted OK (64 bytes)");

    /* Phase 2: Intermediate EXE 4-phase dongle handshake */
    log_line_raw("=== Phase 2: Intermediate Handshake ===");
    req[0] = 0x80;
    encode_variant_a(req + 1, dc_plain + 0, ZERO16, 0, 0, NULL);
    if (!jvs_exchange(hCom, 0x80, req, 33, "im.p1", 1000, resp, sizeof(resp), &rlen) ||
        rlen < 34 || resp[0] != 1 || resp[1] != 1) {
        log_line_raw("ERROR: IM-P1 failed");
        goto cleanup;
    }
    decode_variant_a(dc1, resp + 2, ZERO16);
    log_line_raw("  IM-P1 OK");

    req[0] = 0x86;
    encode_variant_c(req + 1, dc_plain + 16, dc1, 0, 0, NULL);
    if (!jvs_exchange(hCom, 0x80, req, 33, "im.p2", 1000, resp, sizeof(resp), &rlen) ||
        rlen < 34 || resp[0] != 1 || resp[1] != 1) {
        log_line_raw("ERROR: IM-P2 failed");
        goto cleanup;
    }
    decode_variant_c(ak1, resp + 2, dc1);
    log_line_raw("  IM-P2 OK");

    req[0] = 0x80;
    encode_variant_a(req + 1, dc_plain + 0, ZERO16, 0, 0, NULL);
    if (!jvs_exchange(hCom, 0x80, req, 33, "im.p3", 1000, resp, sizeof(resp), &rlen) ||
        rlen < 34 || resp[0] != 1 || resp[1] != 1) {
        log_line_raw("ERROR: IM-P3 failed");
        goto cleanup;
    }
    decode_variant_a(dc2, resp + 2, ZERO16);
    log_line_raw("  IM-P3 OK");

    req[0] = 0x81;
    memcpy(req + 1, dc_plain + 32, 32); /* candidate_lk + candidate_extra */
    if (!jvs_exchange(hCom, 0x80, req, 33, "im.p4", 1000, resp, sizeof(resp), &rlen) ||
        rlen < 34 || resp[0] != 1 || resp[1] != 1) {
        log_line_raw("ERROR: IM-P4 failed");
        goto cleanup;
    }
    decode_variant_c(ak2, resp + 2, dc2);
    memcpy(appkey + 0, ak1, 16);
    memcpy(appkey + 16, ak2, 16);
    log_line_raw("  IM-P4 OK (AppKey derived; dongle primed)");
    ok = 1;

cleanup:
    if (hCom != INVALID_HANDLE_VALUE) {
        CloseHandle(hCom);
        log_line_raw("serial port closed");
    }
    if (zb_buf) VirtualFree(zb_buf, 0, MEM_RELEASE);
    if (hs_enc) VirtualFree(hs_enc, 0, MEM_RELEASE);
    if (im_enc) VirtualFree(im_enc, 0, MEM_RELEASE);
    if (im_dec) VirtualFree(im_dec, 0, MEM_RELEASE);
    if (dc_enc) VirtualFree(dc_enc, 0, MEM_RELEASE);
    return ok;
}

/* ── SNTP Time Sync (UDP/123, XP-safe, zero-CRT) ────────────────────────── */

#define NTP_MIN_VALID_SEC 3786825600u /* 2020-01-01 00:00:00 UTC */

static int is_leap_year(u32 y) {
    return ((y % 4u) == 0u && (y % 100u) != 0u) || ((y % 400u) == 0u);
}

static void ntp_sec_to_systemtime(u32 ntp_sec, u32 ntp_frac, SYSTEMTIME *st) {
    static const u8 mdays[12] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
    u32 days = ntp_sec / 86400u;
    u32 rem  = ntp_sec - days * 86400u;
    u32 dow  = (days + 1u) % 7u; /* 1900-01-01 was Monday (1); Sunday is 0 */
    u32 y = 1900u;
    u32 m;

    for (;;) {
        u32 ydays = is_leap_year(y) ? 366u : 365u;
        if (days < ydays) break;
        days -= ydays;
        y++;
    }

    for (m = 0; m < 12; m++) {
        u32 md = (m == 1u && is_leap_year(y)) ? 29u : (u32)mdays[m];
        if (days < md) break;
        days -= md;
    }

    st->wYear         = (WORD)y;
    st->wMonth        = (WORD)(m + 1u);
    st->wDayOfWeek    = (WORD)dow;
    st->wDay          = (WORD)(days + 1u);
    st->wHour         = (WORD)(rem / 3600u);
    rem %= 3600u;
    st->wMinute       = (WORD)(rem / 60u);
    st->wSecond       = (WORD)(rem % 60u);
    st->wMilliseconds = (WORD)(((ntp_frac >> 16) * 1000u) >> 16);
}

static int enable_systemtime_privilege(void) {
    HANDLE tok = NULL;
    TOKEN_PRIVILEGES tp;
    LUID luid;
    BOOL ok;
    DWORD err;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
        return 0;
    }
    if (!LookupPrivilegeValueA(NULL, "SeSystemtimePrivilege", &luid)) {
        CloseHandle(tok);
        return 0;
    }
    memset(&tp, 0, sizeof(tp));
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    ok = AdjustTokenPrivileges(tok, FALSE, &tp, 0, NULL, NULL);
    err = GetLastError();
    CloseHandle(tok);
    return (ok && err == ERROR_SUCCESS) ? 1 : 0;
}

static int ntp_query_server(const char *host, u32 *out_sec, u32 *out_frac, int *out_net_down) {
    unsigned long addr;
    struct sockaddr_in sa;
    SOCKET s;
    DWORD timeout_ms = 1200u;
    u8 req[48];
    u8 resp[64];
    int r;
    u8 mode, li, stratum;
    u32 tx_sec, tx_frac;

    *out_net_down = 0;

    addr = inet_addr(host);
    if (addr == INADDR_NONE) {
        struct hostent *he = gethostbyname(host);
        if (!he || !he->h_addr_list || !he->h_addr_list[0] || he->h_length != 4) {
            return 0;
        }
        memcpy(&addr, he->h_addr_list[0], 4);
    }

    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        return 0;
    }

    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout_ms, sizeof(timeout_ms));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout_ms, sizeof(timeout_ms));

    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(123);
    sa.sin_addr.s_addr = addr;

    memset(req, 0, sizeof(req));
    req[0] = 0x1B; /* LI=0, VN=3, Mode=3 (client) */

    r = sendto(s, (const char *)req, sizeof(req), 0, (const struct sockaddr *)&sa, sizeof(sa));
    if (r != (int)sizeof(req)) {
        int werr = WSAGetLastError();
        if (werr == WSAENETUNREACH || werr == WSAEHOSTUNREACH) {
            *out_net_down = 1;
        }
        closesocket(s);
        return 0;
    }

    r = recvfrom(s, (char *)resp, sizeof(resp), 0, NULL, NULL);
    closesocket(s);
    if (r < 48) {
        return 0;
    }

    li = (u8)((resp[0] >> 6) & 0x03u);
    mode = (u8)(resp[0] & 0x07u);
    stratum = resp[1];
    if (mode != 4u || li == 3u || stratum < 1u || stratum > 15u) {
        return 0;
    }

    tx_sec = ((u32)resp[40] << 24) | ((u32)resp[41] << 16) |
             ((u32)resp[42] << 8)  |  (u32)resp[43];
    tx_frac = ((u32)resp[44] << 24) | ((u32)resp[45] << 16) |
              ((u32)resp[46] << 8)  |  (u32)resp[47];

    if (tx_sec < NTP_MIN_VALID_SEC) {
        return 0;
    }

    *out_sec = tx_sec;
    *out_frac = tx_frac;
    return 1;
}

static int sync_ntp_time(int dry_run, const char *custom_server) {
    static const char *const default_servers[] = {
        "pool.ntp.org",
        "162.159.200.1",
        "216.239.35.0",
        "time.google.com",
        "time.cloudflare.com",
        "time.windows.com"
    };
    const char *single_server[1];
    const char *const *servers;
    int server_count;
    WSADATA wsa;
    int i, net_down = 0, retried_ip = 0, got = 0;
    u32 tx_sec = 0, tx_frac = 0;
    const char *used_server = NULL;
    SYSTEMTIME st;
    char msg[192];
    StrBuf sb;

    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        log_line_raw("WARNING: NTP WSAStartup failed");
        return 0;
    }

    if (custom_server && custom_server[0]) {
        single_server[0] = custom_server;
        servers = single_server;
        server_count = 1;
    } else {
        servers = default_servers;
        server_count = (int)(sizeof(default_servers) / sizeof(default_servers[0]));
    }

    for (i = 0; i < server_count; i++) {
        const char *host = servers[i];
        int is_raw_ip = (inet_addr(host) != INADDR_NONE);
        if (ntp_query_server(host, &tx_sec, &tx_frac, &net_down)) {
            got = 1;
            used_server = host;
            break;
        }
        if (net_down && is_raw_ip) {
            if (!retried_ip && !(custom_server && custom_server[0])) {
                retried_ip = 1;
                log_line_raw("NTP: network unreachable, waiting 1s and retrying 162.159.200.1...");
                Sleep(1000);
                if (ntp_query_server("162.159.200.1", &tx_sec, &tx_frac, &net_down)) {
                    got = 1;
                    used_server = "162.159.200.1";
                    break;
                }
                if (net_down) {
                    log_line_raw("WARNING: NTP network still unreachable; aborting NTP sync");
                    break;
                }
            } else {
                log_line_raw("WARNING: NTP network unreachable; aborting NTP sync");
                break;
            }
        }
    }

    WSACleanup();

    if (!got) {
        log_line_raw("WARNING: NTP sync failed (no valid server response)");
        return 0;
    }

    ntp_sec_to_systemtime(tx_sec, tx_frac, &st);
    sb_init(&sb, msg, sizeof(msg));
    sb_str(&sb, "NTP UTC=");
    sb_dec_u32(&sb, st.wYear, 4, '0'); sb_ch(&sb, '-');
    sb_dec_u32(&sb, st.wMonth, 2, '0'); sb_ch(&sb, '-');
    sb_dec_u32(&sb, st.wDay, 2, '0'); sb_ch(&sb, ' ');
    sb_dec_u32(&sb, st.wHour, 2, '0'); sb_ch(&sb, ':');
    sb_dec_u32(&sb, st.wMinute, 2, '0'); sb_ch(&sb, ':');
    sb_dec_u32(&sb, st.wSecond, 2, '0'); sb_ch(&sb, '.');
    sb_dec_u32(&sb, st.wMilliseconds, 3, '0');
    sb_str(&sb, " from ");
    sb_str(&sb, used_server);
    log_line_raw(msg);

    if (dry_run) {
        log_line_raw("NTP dry-run (--ntp-test): system clock NOT modified");
        return 1;
    }

    enable_systemtime_privilege();
    if (SetSystemTime(&st)) {
        log_line_raw("NTP: system clock updated");
        return 1;
    }
    log_kv_u32("WARNING: NTP SetSystemTime failed, err=", GetLastError());
    return 0;
}

/* ── Selftest ───────────────────────────────────────────────────────────── */

static int run_selftest(const char *base_dir) {
    /* RFC 1321 test vector: MD5("abc") = 900150983cd24fb0d6963f7d28e17f72 */
    static const u8 md5_abc_exp[16] = {
        0x90,0x01,0x50,0x98,0x3c,0xd2,0x4f,0xb0,0xd6,0x96,0x3f,0x7d,0x28,0xe1,0x7f,0x72
    };
    static const u8 key16[16] = {
        0x01,0x23,0x45,0x67,0x89,0xab,0xcd,0xef,0xfe,0xdc,0xba,0x98,0x76,0x54,0x32,0x10
    };
    static const u8 chain16[16] = {
        0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0x00
    };
    static const u8 filler32[32] = {
        0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,
        0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,0x29,0x2a,0x2b,0x2c,0x2d,0x2e,0x2f
    };
    u8 digest[16], enc[32], dec[16];
    u8 rc4_pt[11], rc4_ct[11], rc4_rt[11];
    u8 jvs_pl[4] = { 0x80, 0xE0, 0xD0, 0x55 };
    u8 wire[64], out_pl[64], rnode = 0;
    int wlen, out_plen = 0, i, got_frame = 0;
    JvsParser parser;

    log_line_raw("=== SELFTEST ===");

    /* MD5 */
    md5_hash((const u8 *)"abc", 3, digest);
    if (!mem_eq(digest, md5_abc_exp, 16)) {
        log_line_raw("FAIL: MD5('abc')");
        return 1;
    }
    log_line_raw("PASS: MD5('abc')");

    /* RC4 round-trip */
    memcpy(rc4_pt, "hello world", 11);
    rc4_decrypt_buf((const u8 *)"testkey", 7, rc4_pt, rc4_ct, 11);
    rc4_decrypt_buf((const u8 *)"testkey", 7, rc4_ct, rc4_rt, 11);
    if (!mem_eq(rc4_pt, rc4_rt, 11)) {
        log_line_raw("FAIL: RC4 round-trip");
        return 1;
    }
    log_kv_hex("PASS: RC4_CT=", rc4_ct, 11);

    /* Variant A deterministic vector + round-trip */
    encode_variant_a(enc, key16, chain16, 1, 0x4A34u, filler32);
    decode_variant_a(dec, enc, chain16);
    if (!mem_eq(dec, key16, 16)) {
        log_line_raw("FAIL: Variant A round-trip");
        return 1;
    }
    log_kv_hex("PASS: VAR_A=", enc, 32);

    /* Variant B deterministic vector + round-trip */
    encode_variant_b(enc, key16, chain16, 1, 0x4A34u, filler32);
    decode_variant_b(dec, enc, chain16);
    if (!mem_eq(dec, key16, 16)) {
        log_line_raw("FAIL: Variant B round-trip");
        return 1;
    }
    log_kv_hex("PASS: VAR_B=", enc, 32);

    /* Variant C deterministic vector + round-trip */
    encode_variant_c(enc, key16, chain16, 1, 0x4A34u, filler32);
    decode_variant_c(dec, enc, chain16);
    if (!mem_eq(dec, key16, 16)) {
        log_line_raw("FAIL: Variant C round-trip");
        return 1;
    }
    log_kv_hex("PASS: VAR_C=", enc, 32);

    /* JVS encode/decode with SYNC/MARK byte stuffing */
    wlen = encode_jvs_frame(0x80, jvs_pl, 4, wire, sizeof(wire));
    if (wlen <= 0) {
        log_line_raw("FAIL: JVS encode");
        return 1;
    }
    jvs_parser_init(&parser);
    for (i = 0; i < wlen; i++) {
        if (jvs_parser_feed_byte(&parser, wire[i], &rnode, out_pl, sizeof(out_pl), &out_plen)) {
            got_frame = 1;
        }
    }
    if (!got_frame || rnode != 0x80 || out_plen != 4 || !mem_eq(out_pl, jvs_pl, 4)) {
        log_line_raw("FAIL: JVS decode/stuffing");
        return 1;
    }
    log_kv_hex("PASS: JVS_WIRE=", wire, wlen);

    /* NTP timestamp -> SYSTEMTIME UTC conversion vectors */
    {
        SYSTEMTIME st;
        ntp_sec_to_systemtime(3786825600u, 0u, &st);
        if (st.wYear != 2020 || st.wMonth != 1 || st.wDay != 1 ||
            st.wHour != 0 || st.wMinute != 0 || st.wSecond != 0 ||
            st.wMilliseconds != 0 || st.wDayOfWeek != 3) {
            log_line_raw("FAIL: NTP_CONV 2020-01-01");
            return 1;
        }
        ntp_sec_to_systemtime(3918198896u, 0x80000000u, &st);
        if (st.wYear != 2024 || st.wMonth != 2 || st.wDay != 29 ||
            st.wHour != 12 || st.wMinute != 34 || st.wSecond != 56 ||
            st.wMilliseconds != 500 || st.wDayOfWeek != 4) {
            log_line_raw("FAIL: NTP_CONV 2024-02-29");
            return 1;
        }
        ntp_sec_to_systemtime(4006800000u, 0u, &st);
        if (st.wYear != 2026 || st.wMonth != 12 || st.wDay != 21 ||
            st.wHour != 0 || st.wMinute != 0 || st.wSecond != 0 ||
            st.wMilliseconds != 0 || st.wDayOfWeek != 1) {
            log_line_raw("FAIL: NTP_CONV 2026-12-21");
            return 1;
        }
        log_line_raw("PASS: NTP_CONV");
    }

    /* Optional ZEROBoot / host secdata extraction */
    if (base_dir && base_dir[0]) {
        char path[MAX_PATH], guid_str[32], rel[64];
        u8 *zb_buf = NULL, *hs_enc = NULL;
        u32 zb_len = 0, hs_len = 0;
        u8 im_guid[14], zb_key[14], hs_guid[14], hs_plain[64];

        build_path(path, base_dir, "ZEROBoot.exe");
        zb_buf = read_entire_file(path, &zb_len);
        if (!zb_buf) {
            log_kv_str("FAIL: cannot read ", path);
            return 1;
        }
        if (!pe_read_rva(zb_buf, zb_len, ZEROBOOT_RVA_INTERMEDIATE_GUID, im_guid, 14) ||
            !pe_read_rva(zb_buf, zb_len, ZEROBOOT_RVA_KEY_MATERIAL, zb_key, 14) ||
            !pe_read_rva(zb_buf, zb_len, ZEROBOOT_RVA_HOST_SECDATA_GUID, hs_guid, 14)) {
            VirtualFree(zb_buf, 0, MEM_RELEASE);
            log_line_raw("FAIL: ZEROBoot.exe RVA extract");
            return 1;
        }
        VirtualFree(zb_buf, 0, MEM_RELEASE);

        format_guid(guid_str, im_guid);
        log_kv_str("ZB_IM_GUID=", guid_str);
        format_guid(guid_str, hs_guid);
        log_kv_str("ZB_HS_GUID=", guid_str);
        log_kv_hex("ZB_KEY=", zb_key, 14);

        str_copy(rel, sizeof(rel), "zero\\");
        str_cat(rel, sizeof(rel), guid_str);
        build_path(path, base_dir, rel);
        hs_enc = read_entire_file(path, &hs_len);
        if (!hs_enc || hs_len != 64u) {
            if (hs_enc) VirtualFree(hs_enc, 0, MEM_RELEASE);
            log_kv_str("FAIL: bad host secdata ", path);
            return 1;
        }
        rc4_decrypt_buf(zb_key, 14, hs_enc, hs_plain, 64);
        VirtualFree(hs_enc, 0, MEM_RELEASE);
        log_kv_hex("HS_PLAIN=", hs_plain, 64);
    }

    log_line_raw("ALL SELFTESTS PASSED");
    return 0;
}

/* ── Minimal command-line tokenizer (no CRT) ────────────────────────────── */

static const char *next_arg(const char *p, char *out, int cap) {
    int i = 0, quoted = 0;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) { out[0] = '\0'; return p; }
    while (*p) {
        if (*p == '"') {
            quoted = !quoted;
            p++;
            continue;
        }
        if (!quoted && (*p == ' ' || *p == '\t')) break;
        if (i < cap - 1) out[i++] = *p;
        p++;
    }
    out[i] = '\0';
    return p;
}

/* ── Entry Point ────────────────────────────────────────────────────────── */

void __cdecl mainCRTStartup(void) {
    const char *p = GetCommandLineA();
    char tok[MAX_PATH];
    char base_dir[MAX_PATH];
    char port_name[32];
    char log_path[MAX_PATH];
    char custom_ntp[128];
    int selftest = 0;
    int ntp_test = 0;
    int no_ntp = 0;
    int no_server = 0;
    int remote_certs = 0;
    int no_launch = 0;
    int skip_preamble = 0;
    int has_base_dir = 0;
    int rc = 0;

    str_copy(base_dir, sizeof(base_dir), "C:\\");
    str_copy(port_name, sizeof(port_name), "COM1");
    str_copy(log_path, sizeof(log_path), "D:\\gc-prime.log");
    custom_ntp[0] = '\0';

    /* Skip argv[0] */
    p = next_arg(p, tok, sizeof(tok));
    while (*p) {
        p = next_arg(p, tok, sizeof(tok));
        if (!tok[0]) break;
        if (str_eq_i(tok, "--selftest")) {
            selftest = 1;
        } else if (str_eq_i(tok, "--ntp-test")) {
            ntp_test = 1;
        } else if (str_eq_i(tok, "--no-ntp")) {
            no_ntp = 1;
        } else if (str_eq_i(tok, "--ntp-server")) {
            p = next_arg(p, custom_ntp, sizeof(custom_ntp));
        } else if (str_eq_i(tok, "--no-server")) {
            no_server = 1;
        } else if (str_eq_i(tok, "--remote-certs")) {
            remote_certs = 1;
        } else if (str_eq_i(tok, "--no-launch")) {
            no_launch = 1;
        } else if (str_eq_i(tok, "--skip-preamble")) {
            skip_preamble = 1;
        } else if (str_eq_i(tok, "--base-dir")) {
            p = next_arg(p, base_dir, sizeof(base_dir));
            has_base_dir = 1;
        } else if (str_eq_i(tok, "--port")) {
            p = next_arg(p, port_name, sizeof(port_name));
        } else if (str_eq_i(tok, "--log")) {
            p = next_arg(p, log_path, sizeof(log_path));
        }
    }

    if ((selftest || ntp_test) && str_eq_i(log_path, "D:\\gc-prime.log")) {
        /* Avoid accidentally creating D:\gc-prime.log during workbench selftest/ntp-test */
        log_path[0] = '\0';
    }

    log_open(log_path);

    if (selftest) {
        rc = run_selftest(has_base_dir ? base_dir : NULL);
        log_close();
        ExitProcess((UINT)rc);
    }

    if (ntp_test) {
        rc = sync_ntp_time(1, custom_ntp[0] ? custom_ntp : NULL) ? 0 : 1;
        log_close();
        ExitProcess((UINT)rc);
    }

    log_line_raw("========================================");
    log_line_raw("gc_prime boot launcher starting");

    if (run_priming(base_dir, port_name, skip_preamble)) {
        log_line_raw("RESULT: priming SUCCEEDED");
        rc = 0;
    } else {
        log_line_raw("RESULT: priming FAILED (launching game anyway unless --no-launch)");
        rc = 1;
    }

    if (!no_ntp) {
        sync_ntp_time(0, custom_ntp[0] ? custom_ntp : NULL);
    } else {
        log_line_raw("--no-ntp specified; skipping NTP time sync");
    }

    if (!no_launch) {
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;

        if (no_server) {
            log_line_raw("--no-server specified; skipping local gc_server.exe");
        } else if (remote_certs) {
            /* Remote LAN server mode: import root.pfx & set DisableLocalServer=1 without listening */
            memset(&si, 0, sizeof(si));
            si.cb = sizeof(si);
            memset(&pi, 0, sizeof(pi));
            log_line_raw("remote-certs mode: running gc_server.exe --install-certs-only...");
            if (CreateProcessA("D:\\gc-server\\gc_server.exe",
                               "\"D:\\gc-server\\gc_server.exe\" --data-dir D:\\gc-server --install-certs-only",
                               NULL, NULL, FALSE, CREATE_NO_WINDOW,
                               NULL, "D:\\gc-server", &si, &pi)) {
                DWORD wr = WaitForSingleObject(pi.hProcess, 5000);
                log_kv_u32("gc_server.exe --install-certs-only wait rc=", wr);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            } else {
                log_kv_u32("WARNING: CreateProcessA(gc_server.exe --install-certs-only) failed, err=", GetLastError());
            }
        } else {
            /* Start local NESYS server (D:\gc-server\gc_server.exe) hidden before game.exe */
            memset(&si, 0, sizeof(si));
            si.cb = sizeof(si);
            memset(&pi, 0, sizeof(pi));
            log_line_raw("starting D:\\gc-server\\gc_server.exe...");
            if (CreateProcessA("D:\\gc-server\\gc_server.exe",
                               "\"D:\\gc-server\\gc_server.exe\" --data-dir D:\\gc-server",
                               NULL, NULL, FALSE, CREATE_NO_WINDOW,
                               NULL, "D:\\gc-server", &si, &pi)) {
                log_kv_u32("started gc_server.exe PID=", pi.dwProcessId);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                Sleep(500);
            } else {
                log_kv_u32("WARNING: CreateProcessA(gc_server.exe) failed, err=", GetLastError());
            }
        }

        Sleep(100);
        memset(&si, 0, sizeof(si));
        si.cb = sizeof(si);
        memset(&pi, 0, sizeof(pi));
        log_line_raw("launching Z:\\GC\\game.exe...");
        if (CreateProcessA("Z:\\GC\\game.exe", NULL, NULL, NULL, FALSE,
                           0, NULL, "Z:\\GC", &si, &pi)) {
            log_kv_u32("launched game.exe PID=", pi.dwProcessId);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        } else {
            log_kv_u32("ERROR: CreateProcessA(Z:\\GC\\game.exe) failed, err=", GetLastError());
            rc = 2;
        }
    } else {
        log_line_raw("--no-launch specified; exiting");
    }

    log_close();
    ExitProcess((UINT)rc);
}
