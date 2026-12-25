/*
 * gc_server.c - Native Windows XP (x86) zero-CRT local NESYS server
 * for Groove Coaster 4.74 (Type X Zero).
 *
 * Ports the essential game protocol from asesidaa/GC-local-server-rewrite:
 *   - HTTP (default :80) and Schannel HTTPS (default :443)
 *   - Auto-loads <data-dir>\certs\root.pfx and cert.pfx (MD5, 3DES/SHA1 PFX)
 *     and installs them into LocalMachine\Root and LocalMachine\My (unless
 *     --no-cert-install is passed)
 *   - Persistent flat-file per-card storage under <data-dir>\cards\<card_no>\
 *     supporting both 16-digit NESiCA and 16-char hex AIC FeliCa IDm
 *
 * Links ONLY standard Windows XP system libraries:
 *   kernel32.lib ws2_32.lib secur32.lib crypt32.lib advapi32.lib
 *
 * Build (MSVC 2022 x86, zero CRT, XP subsystem 5.01):
 *   cl /nologo /O2 /GS- /Zl /W3 gc_server.c /Fe:gc_server.exe ^
 *      /link /NODEFAULTLIB /SUBSYSTEM:CONSOLE,5.01 /ENTRY:mainCRTStartup ^
 *      kernel32.lib ws2_32.lib secur32.lib crypt32.lib advapi32.lib
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef SECURITY_WIN32
#define SECURITY_WIN32
#endif

#include <winsock2.h>
#include <windows.h>
#include <wincrypt.h>
#include <security.h>
#include <schannel.h>

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;

/* ── Zero-CRT intrinsics & memory helpers ───────────────────────────────── */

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

static void *halloc(u32 sz) {
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sz ? sz : 1u);
}

static void *hrealloc(void *p, u32 sz) {
    if (!p) return halloc(sz);
    return HeapReAlloc(GetProcessHeap(), 0, p, sz ? sz : 1u);
}

static void hfree(void *p) {
    if (p) HeapFree(GetProcessHeap(), 0, p);
}

static u32 rd_u32_le(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static void wr_u32_le(u8 *p, u32 v) {
    p[0] = (u8)(v & 0xFF);
    p[1] = (u8)((v >> 8) & 0xFF);
    p[2] = (u8)((v >> 16) & 0xFF);
    p[3] = (u8)((v >> 24) & 0xFF);
}

/* ── String helpers ─────────────────────────────────────────────────────── */

static int str_len(const char *s) {
    int n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

static void str_copy(char *dst, int cap, const char *src) {
    int i = 0;
    if (cap <= 0) return;
    if (!src) { dst[0] = '\0'; return; }
    while (src[i] && i < cap - 1) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static void str_cat(char *dst, int cap, const char *src) {
    int len = str_len(dst);
    int i = 0;
    if (!src) return;
    while (src[i] && len + i < cap - 1) { dst[len + i] = src[i]; i++; }
    dst[len + i] = '\0';
}

static char ch_lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int str_eq(const char *a, const char *b) {
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

static int str_eq_i(const char *a, const char *b) {
    while (*a && *b) { if (ch_lower(*a) != ch_lower(*b)) return 0; a++; b++; }
    return *a == *b;
}

static int str_starts_i(const char *s, const char *prefix) {
    while (*prefix) {
        if (ch_lower(*s) != ch_lower(*prefix)) return 0;
        s++; prefix++;
    }
    return 1;
}

static int str_ends_i(const char *s, const char *suffix) {
    int ls = str_len(s), lf = str_len(suffix);
    if (ls < lf) return 0;
    return str_eq_i(s + ls - lf, suffix);
}

static const char *str_find(const char *hay, const char *needle) {
    int nlen = str_len(needle);
    if (nlen == 0) return hay;
    while (*hay) {
        int i = 0;
        while (i < nlen && hay[i] && hay[i] == needle[i]) i++;
        if (i == nlen) return hay;
        hay++;
    }
    return NULL;
}

static u32 parse_u32(const char *s) {
    u32 v = 0;
    if (!s) return 0;
    while (*s == ' ' || *s == '\t') s++;
    while (*s >= '0' && *s <= '9') {
        v = v * 10u + (u32)(*s - '0');
        s++;
    }
    return v;
}

static void fmt_u32(char *out, int cap, u32 v) {
    char tmp[16];
    int n = 0, i = 0;
    if (cap <= 0) return;
    if (v == 0) tmp[n++] = '0';
    else {
        while (v > 0 && n < 16) {
            u32 q = v / 10u;
            tmp[n++] = (char)('0' + (v - q * 10u));
            v = q;
        }
    }
    while (n > 0 && i < cap - 1) out[i++] = tmp[--n];
    out[i] = '\0';
}

static void fmt_u32_pad(char *out, int cap, u32 v, int width) {
    char tmp[16];
    int n = 0, i = 0;
    if (cap <= 0) return;
    if (v == 0) tmp[n++] = '0';
    else {
        while (v > 0 && n < 16) {
            u32 q = v / 10u;
            tmp[n++] = (char)('0' + (v - q * 10u));
            v = q;
        }
    }
    while (n < width && i < cap - 1) { out[i++] = '0'; width--; }
    while (n > 0 && i < cap - 1) out[i++] = tmp[--n];
    out[i] = '\0';
}

/* ── Dynamic String Buffer (heap-backed) ────────────────────────────────── */

typedef struct {
    char *data;
    u32   len;
    u32   cap;
} DynBuf;

static int db_init(DynBuf *db, u32 initial) {
    db->cap = initial ? initial : 4096u;
    db->len = 0;
    db->data = (char *)halloc(db->cap);
    if (!db->data) return 0;
    db->data[0] = '\0';
    return 1;
}

static void db_free(DynBuf *db) {
    if (db->data) { hfree(db->data); db->data = NULL; }
    db->len = 0; db->cap = 0;
}

static int db_reserve(DynBuf *db, u32 extra) {
    u32 need = db->len + extra + 1u;
    u32 ncap;
    char *nd;
    if (need <= db->cap) return 1;
    ncap = db->cap ? db->cap : 4096u;
    while (ncap < need) ncap *= 2u;
    nd = (char *)hrealloc(db->data, ncap);
    if (!nd) return 0;
    db->data = nd;
    db->cap = ncap;
    return 1;
}

static void db_append_n(DynBuf *db, const char *s, u32 n) {
    if (!s || n == 0) return;
    if (!db_reserve(db, n)) return;
    memcpy(db->data + db->len, s, n);
    db->len += n;
    db->data[db->len] = '\0';
}

static void db_str(DynBuf *db, const char *s) {
    if (s) db_append_n(db, s, (u32)str_len(s));
}

static void db_u32(DynBuf *db, u32 v) {
    char b[16];
    fmt_u32(b, sizeof(b), v);
    db_str(db, b);
}

static void db_ch(DynBuf *db, char c) {
    db_append_n(db, &c, 1);
}

static void db_xml_esc(DynBuf *db, const char *s) {
    if (!s) return;
    while (*s) {
        if (*s == '&') db_str(db, "&amp;");
        else if (*s == '<') db_str(db, "&lt;");
        else if (*s == '>') db_str(db, "&gt;");
        else if (*s == '"') db_str(db, "&quot;");
        else db_ch(db, *s);
        s++;
    }
}

/* ── Globals ────────────────────────────────────────────────────────────── */

static char g_data_dir[MAX_PATH];
static u16  g_http_port = 80;
static u16  g_https_port = 443;
static int  g_install_certs = 1;

static CRITICAL_SECTION g_log_cs;
static CRITICAL_SECTION g_db_cs;
static HANDLE g_log_handle = INVALID_HANDLE_VALUE;
static HANDLE g_stdout = INVALID_HANDLE_VALUE;

static HCERTSTORE g_root_pfx_store = NULL;
static HCERTSTORE g_cert_pfx_store = NULL;
static PCCERT_CONTEXT g_server_cert = NULL;
static CredHandle g_tls_cred;
static int g_tls_ready = 0;

/* ── Logging ────────────────────────────────────────────────────────────── */

static void log_open(void) {
    char path[MAX_PATH];
    g_stdout = GetStdHandle(STD_OUTPUT_HANDLE);
    str_copy(path, sizeof(path), g_data_dir);
    if (path[str_len(path) - 1] != '\\') str_cat(path, sizeof(path), "\\");
    str_cat(path, sizeof(path), "gc-server.log");
    g_log_handle = CreateFileA(
        path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_log_handle != INVALID_HANDLE_VALUE) {
        SetFilePointer(g_log_handle, 0, NULL, FILE_END);
    }
}

static void log_msg(const char *msg) {
    char line[768];
    char num[16];
    SYSTEMTIME st;
    DWORD written = 0;
    int len;

    EnterCriticalSection(&g_log_cs);
    GetLocalTime(&st);
    line[0] = '['; line[1] = '\0';
    fmt_u32_pad(num, sizeof(num), st.wYear, 4); str_cat(line, sizeof(line), num); str_cat(line, sizeof(line), "-");
    fmt_u32_pad(num, sizeof(num), st.wMonth, 2); str_cat(line, sizeof(line), num); str_cat(line, sizeof(line), "-");
    fmt_u32_pad(num, sizeof(num), st.wDay, 2); str_cat(line, sizeof(line), num); str_cat(line, sizeof(line), " ");
    fmt_u32_pad(num, sizeof(num), st.wHour, 2); str_cat(line, sizeof(line), num); str_cat(line, sizeof(line), ":");
    fmt_u32_pad(num, sizeof(num), st.wMinute, 2); str_cat(line, sizeof(line), num); str_cat(line, sizeof(line), ":");
    fmt_u32_pad(num, sizeof(num), st.wSecond, 2); str_cat(line, sizeof(line), num); str_cat(line, sizeof(line), "] ");
    str_cat(line, sizeof(line), msg);
    str_cat(line, sizeof(line), "\r\n");
    len = str_len(line);
    if (g_stdout != INVALID_HANDLE_VALUE && g_stdout != NULL) {
        WriteFile(g_stdout, line, (DWORD)len, &written, NULL);
    }
    if (g_log_handle != INVALID_HANDLE_VALUE) {
        WriteFile(g_log_handle, line, (DWORD)len, &written, NULL);
    }
    LeaveCriticalSection(&g_log_cs);
}

static void log_kv_u32(const char *prefix, u32 v) {
    char buf[256], num[16];
    str_copy(buf, sizeof(buf), prefix);
    fmt_u32(num, sizeof(num), v);
    str_cat(buf, sizeof(buf), num);
    log_msg(buf);
}

static void log_kv_hex32(const char *prefix, u32 v) {
    static const char hex[] = "0123456789abcdef";
    char buf[256], num[12];
    int i;
    num[0] = '0'; num[1] = 'x';
    for (i = 0; i < 8; i++) num[2 + i] = hex[(v >> ((7 - i) * 4)) & 0xFu];
    num[10] = '\0';
    str_copy(buf, sizeof(buf), prefix);
    str_cat(buf, sizeof(buf), num);
    log_msg(buf);
}

static void log_kv_str(const char *prefix, const char *v) {
    char buf[512];
    str_copy(buf, sizeof(buf), prefix);
    str_cat(buf, sizeof(buf), v);
    log_msg(buf);
}

static void now_str(char out[32]) {
    SYSTEMTIME st;
    char n[16];
    GetLocalTime(&st);
    out[0] = '\0';
    fmt_u32_pad(n, sizeof(n), st.wYear, 4); str_cat(out, 32, n); str_cat(out, 32, "-");
    fmt_u32_pad(n, sizeof(n), st.wMonth, 2); str_cat(out, 32, n); str_cat(out, 32, "-");
    fmt_u32_pad(n, sizeof(n), st.wDay, 2); str_cat(out, 32, n); str_cat(out, 32, " ");
    fmt_u32_pad(n, sizeof(n), st.wHour, 2); str_cat(out, 32, n); str_cat(out, 32, ":");
    fmt_u32_pad(n, sizeof(n), st.wMinute, 2); str_cat(out, 32, n); str_cat(out, 32, ":");
    fmt_u32_pad(n, sizeof(n), st.wSecond, 2); str_cat(out, 32, n);
}

/* ── RFC 1321 MD5 (for certify.php ticket) ──────────────────────────────── */

typedef struct {
    u32 state[4];
    u32 count[2];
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
        7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
        5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
        4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
        6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21
    };
    u32 M[16], a = state[0], b = state[1], c = state[2], d = state[3], i;
    for (i = 0; i < 16; i++) M[i] = rd_u32_le(block + i * 4);
    for (i = 0; i < 64; i++) {
        u32 f, g, tmp;
        if (i < 16)      { f = (b & c) | ((~b) & d); g = i; }
        else if (i < 32) { f = (d & b) | ((~d) & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d;            g = (3 * i + 5) & 15; }
        else             { f = c ^ (b | (~d));       g = (7 * i) & 15; }
        tmp = d; d = c; c = b;
        b = b + MD5_ROTL(a + f + K[i] + M[g], S[i]);
        a = tmp;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
}

static void md5_update(MD5Ctx *ctx, const u8 *in, u32 len) {
    u32 idx = (ctx->count[0] >> 3) & 63u;
    u32 bits_lo = len << 3, bits_hi = len >> 29;
    u32 part = 64u - idx, i = 0;
    ctx->count[0] += bits_lo;
    if (ctx->count[0] < bits_lo) ctx->count[1]++;
    ctx->count[1] += bits_hi;
    if (len >= part) {
        memcpy(ctx->buffer + idx, in, part);
        md5_transform(ctx->state, ctx->buffer);
        for (i = part; i + 63u < len; i += 64u) md5_transform(ctx->state, in + i);
        idx = 0;
    }
    if (i < len) memcpy(ctx->buffer + idx, in + i, len - i);
}

static void md5_hex(const char *s, char out[33]) {
    static const char hex[] = "0123456789abcdef";
    MD5Ctx ctx;
    u8 bits[8], pad[64], digest[16];
    u32 idx, pad_len, i;
    ctx.count[0] = 0; ctx.count[1] = 0;
    ctx.state[0] = 0x67452301u; ctx.state[1] = 0xefcdab89u;
    ctx.state[2] = 0x98badcfeu; ctx.state[3] = 0x10325476u;
    md5_update(&ctx, (const u8 *)s, (u32)str_len(s));
    memset(pad, 0, sizeof(pad)); pad[0] = 0x80;
    wr_u32_le(bits, ctx.count[0]); wr_u32_le(bits + 4, ctx.count[1]);
    idx = (ctx.count[0] >> 3) & 63u;
    pad_len = (idx < 56u) ? (56u - idx) : (120u - idx);
    md5_update(&ctx, pad, pad_len);
    md5_update(&ctx, bits, 8);
    wr_u32_le(digest + 0, ctx.state[0]); wr_u32_le(digest + 4, ctx.state[1]);
    wr_u32_le(digest + 8, ctx.state[2]); wr_u32_le(digest + 12, ctx.state[3]);
    for (i = 0; i < 16; i++) {
        out[i * 2]     = hex[(digest[i] >> 4) & 0xF];
        out[i * 2 + 1] = hex[digest[i] & 0xF];
    }
    out[32] = '\0';
}

/* ── File I/O helpers ───────────────────────────────────────────────────── */

static void build_path(char out[MAX_PATH], const char *base, const char *rel) {
    int len;
    str_copy(out, MAX_PATH, base);
    len = str_len(out);
    if (len > 0 && out[len - 1] != '\\' && out[len - 1] != '/') str_cat(out, MAX_PATH, "\\");
    str_cat(out, MAX_PATH, rel);
}

static u8 *read_file_all(const char *path, u32 *out_len) {
    HANDLE h;
    DWORD sz, got = 0;
    u8 *buf;
    *out_len = 0;
    h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE) { CloseHandle(h); return NULL; }
    buf = (u8 *)halloc(sz + 1u);
    if (!buf) { CloseHandle(h); return NULL; }
    if (sz > 0 && (!ReadFile(h, buf, sz, &got, NULL) || got != sz)) {
        hfree(buf);
        CloseHandle(h);
        return NULL;
    }
    buf[sz] = '\0';
    CloseHandle(h);
    *out_len = sz;
    return buf;
}

static int write_file_all(const char *path, const void *data, u32 len) {
    HANDLE h;
    DWORD written = 0;
    h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (len > 0 && (!WriteFile(h, data, len, &written, NULL) || written != len)) {
        CloseHandle(h);
        return 0;
    }
    CloseHandle(h);
    return 1;
}

/* ── URL / XML parsing helpers ──────────────────────────────────────────── */

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode(const char *src, int src_len, char *dst, int dst_cap) {
    int i = 0, o = 0;
    while (i < src_len && o < dst_cap - 1) {
        if (src[i] == '+') {
            dst[o++] = ' ';
            i++;
        } else if (src[i] == '%' && i + 2 < src_len) {
            int hi = hex_val(src[i + 1]);
            int lo = hex_val(src[i + 2]);
            if (hi >= 0 && lo >= 0) {
                dst[o++] = (char)((hi << 4) | lo);
                i += 3;
            } else {
                dst[o++] = src[i++];
            }
        } else {
            dst[o++] = src[i++];
        }
    }
    dst[o] = '\0';
}

/* Extracts parameter `name` from query/form string into out[cap]. Returns 1 if found. */
static int get_param(const char *src, const char *name, char *out, int cap) {
    int nlen = str_len(name);
    const char *p = src;
    out[0] = '\0';
    if (!src || !*src) return 0;
    while (*p) {
        const char *amp = p;
        const char *eq = NULL;
        while (*amp && *amp != '&') {
            if (!eq && *amp == '=') eq = amp;
            amp++;
        }
        if (eq && (int)(eq - p) == nlen) {
            int i, match = 1;
            for (i = 0; i < nlen; i++) {
                if (p[i] != name[i]) { match = 0; break; }
            }
            if (match) {
                url_decode(eq + 1, (int)(amp - (eq + 1)), out, cap);
                return 1;
            }
        }
        p = (*amp == '&') ? (amp + 1) : amp;
    }
    return 0;
}

static int xml_get_tag(const char *xml, const char *tag, char *out, int cap) {
    char open_tag[64], close_tag[64];
    const char *s, *e;
    int len;
    out[0] = '\0';
    if (!xml || !*xml) return 0;
    str_copy(open_tag, sizeof(open_tag), "<");
    str_cat(open_tag, sizeof(open_tag), tag);
    str_cat(open_tag, sizeof(open_tag), ">");
    str_copy(close_tag, sizeof(close_tag), "</");
    str_cat(close_tag, sizeof(close_tag), tag);
    str_cat(close_tag, sizeof(close_tag), ">");
    s = str_find(xml, open_tag);
    if (!s) return 0;
    s += str_len(open_tag);
    e = str_find(s, close_tag);
    if (!e) return 0;
    len = (int)(e - s);
    if (len >= cap) len = cap - 1;
    memcpy(out, s, (size_t)len);
    out[len] = '\0';
    return 1;
}

static void sanitize_card_id(const char *in, char out[32]) {
    int i = 0, o = 0;
    while (in[i] && o < 31) {
        char c = in[i++];
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') || c == '_' || c == '-') {
            out[o++] = c;
        }
    }
    out[o] = '\0';
}

/* ── Certificate Loading & Schannel Initialization ──────────────────────── */

static HCERTSTORE load_pfx_store(const char *pfx_path) {
    CRYPT_DATA_BLOB blob;
    u8 *buf;
    u32 len = 0;
    HCERTSTORE store;

    buf = read_file_all(pfx_path, &len);
    if (!buf || len == 0) {
        log_kv_str("ERROR: cannot read PFX: ", pfx_path);
        hfree(buf);
        return NULL;
    }
    blob.cbData = len;
    blob.pbData = buf;
    store = PFXImportCertStore(&blob, L"", CRYPT_MACHINE_KEYSET | CRYPT_EXPORTABLE);
    if (!store) {
        store = PFXImportCertStore(&blob, L"", CRYPT_USER_KEYSET | CRYPT_EXPORTABLE);
    }
    hfree(buf);
    if (!store) {
        log_kv_u32("ERROR: PFXImportCertStore failed, err=", GetLastError());
    }
    return store;
}

static void install_store_certs(HCERTSTORE src, DWORD location_flag,
                                const char *sys_store_name, const char *label) {
    HCERTSTORE dst;
    PCCERT_CONTEXT ctx = NULL;
    dst = CertOpenStore(
        CERT_STORE_PROV_SYSTEM_A, 0, 0,
        location_flag,
        sys_store_name);
    if (!dst) {
        log_kv_str("WARNING: CertOpenStore failed for ", label);
        return;
    }
    while ((ctx = CertEnumCertificatesInStore(src, ctx)) != NULL) {
        if (!CertAddCertificateContextToStore(dst, ctx, CERT_STORE_ADD_REPLACE_EXISTING, NULL)) {
            log_kv_u32("WARNING: CertAddCertificateContextToStore failed, err=", GetLastError());
        }
    }
    CertCloseStore(dst, 0);
    log_kv_str("installed certs into ", label);
}

static void configure_nesys_registry(void) {
    char log_dir[MAX_PATH];
    HKEY hk = NULL;
    DWORD disp = 0;
    LONG rc;

    build_path(log_dir, g_data_dir, "nesys-log");
    CreateDirectoryA(log_dir, NULL);

    rc = RegCreateKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\TAITO", 0, NULL,
                         REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, NULL, &hk, &disp);
    if (rc == ERROR_SUCCESS) {
        DWORD one = 1;
        rc = RegSetValueExA(hk, "DisableLocalServer", 0, REG_DWORD,
                            (const BYTE *)&one, sizeof(one));
        RegCloseKey(hk);
        log_kv_u32("reg HKLM\\SOFTWARE\\TAITO\\DisableLocalServer=1 rc=", (u32)rc);
    } else {
        log_kv_u32("WARNING: RegCreateKeyExA(SOFTWARE\\TAITO) rc=", (u32)rc);
    }

    hk = NULL;
    rc = RegCreateKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\taito\\typex", 0, NULL,
                         REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, NULL, &hk, &disp);
    if (rc == ERROR_SUCCESS) {
        DWORD lvl = 3;
        LONG rc1 = RegSetValueExA(hk, "LogLevel", 0, REG_DWORD,
                                  (const BYTE *)&lvl, sizeof(lvl));
        LONG rc2 = RegSetValueExA(hk, "LogPath", 0, REG_SZ,
                                  (const BYTE *)log_dir, (DWORD)(str_len(log_dir) + 1));
        RegCloseKey(hk);
        log_kv_u32("reg HKLM\\SOFTWARE\\taito\\typex\\LogLevel=3 rc=", (u32)rc1);
        log_kv_u32("reg HKLM\\SOFTWARE\\taito\\typex\\LogPath rc=", (u32)rc2);
    } else {
        log_kv_u32("WARNING: RegCreateKeyExA(SOFTWARE\\taito\\typex) rc=", (u32)rc);
    }
}

static void stop_iis_if_running(void) {
    SC_HANDLE scm = OpenSCManagerA(NULL, NULL, SC_MANAGER_CONNECT);
    SC_HANDLE svc;
    SERVICE_STATUS ss;
    int i;
    if (!scm) {
        log_kv_u32("WARNING: OpenSCManagerA failed, err=", GetLastError());
        return;
    }
    svc = OpenServiceA(scm, "W3SVC", SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!svc) {
        CloseServiceHandle(scm);
        return;
    }
    if (QueryServiceStatus(svc, &ss) && ss.dwCurrentState != SERVICE_STOPPED &&
        ss.dwCurrentState != SERVICE_STOP_PENDING) {
        if (ControlService(svc, SERVICE_CONTROL_STOP, &ss)) {
            log_msg("stopping W3SVC (IIS 5.1)...");
        } else {
            log_kv_u32("WARNING: ControlService(W3SVC STOP) failed, err=", GetLastError());
        }
    }
    for (i = 0; i < 10; i++) {
        if (QueryServiceStatus(svc, &ss) && ss.dwCurrentState == SERVICE_STOPPED) {
            log_msg("W3SVC stopped");
            break;
        }
        Sleep(100);
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
}

static int init_tls(void) {
    char pfx_path[MAX_PATH];
    PCCERT_CONTEXT ctx = NULL;
    SCHANNEL_CRED cred;
    TimeStamp ts;
    SECURITY_STATUS ss;

    build_path(pfx_path, g_data_dir, "certs\\root.pfx");
    g_root_pfx_store = load_pfx_store(pfx_path);
    if (g_root_pfx_store && g_install_certs) {
        install_store_certs(g_root_pfx_store, CERT_SYSTEM_STORE_LOCAL_MACHINE, "Root", "LocalMachine\\Root");
        install_store_certs(g_root_pfx_store, CERT_SYSTEM_STORE_LOCAL_MACHINE, "My",   "LocalMachine\\My");
        install_store_certs(g_root_pfx_store, CERT_SYSTEM_STORE_CURRENT_USER,  "My",   "CurrentUser\\My");
    }

    build_path(pfx_path, g_data_dir, "certs\\cert.pfx");
    g_cert_pfx_store = load_pfx_store(pfx_path);
    if (!g_cert_pfx_store) {
        log_msg("ERROR: HTTPS disabled (no cert.pfx)");
        return 0;
    }
    if (g_install_certs) {
        install_store_certs(g_cert_pfx_store, CERT_SYSTEM_STORE_LOCAL_MACHINE, "My", "LocalMachine\\My");
        install_store_certs(g_cert_pfx_store, CERT_SYSTEM_STORE_CURRENT_USER,  "My", "CurrentUser\\My");
    }

    /* Pick the certificate that has an associated private key (leaf server cert) */
    while ((ctx = CertEnumCertificatesInStore(g_cert_pfx_store, ctx)) != NULL) {
        DWORD cb = 0;
        if (CertGetCertificateContextProperty(ctx, CERT_KEY_PROV_INFO_PROP_ID, NULL, &cb)) {
            g_server_cert = CertDuplicateCertificateContext(ctx);
            break;
        }
    }
    if (!g_server_cert) {
        log_msg("ERROR: no cert with private key found in cert.pfx");
        return 0;
    }

    memset(&cred, 0, sizeof(cred));
    cred.dwVersion = SCHANNEL_CRED_VERSION;
    cred.cCreds = 1;
    cred.paCred = &g_server_cert;
    /* 0 = use OS default enabled protocols (SSL3/TLS1.0 on XP, TLS1.2/1.3 on Win10/11) */
    cred.grbitEnabledProtocols = 0;
    cred.dwFlags = SCH_CRED_NO_DEFAULT_CREDS;

    ss = AcquireCredentialsHandleA(
        NULL, UNISP_NAME_A, SECPKG_CRED_INBOUND,
        NULL, &cred, NULL, NULL, &g_tls_cred, &ts);
    if (ss != SEC_E_OK) {
        log_kv_u32("ERROR: AcquireCredentialsHandleA failed, status=", (u32)ss);
        return 0;
    }
    g_tls_ready = 1;
    log_msg("TLS credentials ready (Schannel)");
    return 1;
}

/* ── Socket & Schannel TLS Transport ────────────────────────────────────── */

static int sock_send_all(SOCKET s, const char *buf, int len) {
    int sent = 0;
    while (sent < len) {
        int r = send(s, buf + sent, len - sent, 0);
        if (r <= 0) return 0;
        sent += r;
    }
    return 1;
}

#define TLS_BUF_SZ 32768u

typedef struct {
    SOCKET sock;
    int    is_tls;
    CtxtHandle ctx;
    int    has_ctx;
    SecPkgContext_StreamSizes sizes;
    u8    *in_buf;
    u32    in_len;
    u8    *dec_buf;
    u32    dec_pos;
    u32    dec_len;
    u8    *enc_buf;
    u32    enc_cap;
    int    eof;
} Conn;

static int tls_handshake(Conn *c) {
    SecBufferDesc in_desc, out_desc;
    SecBuffer in_b[2], out_b[1];
    DWORD ctx_attr = 0;
    TimeStamp ts;
    SECURITY_STATUS ss = SEC_I_CONTINUE_NEEDED;
    int first = 1;

    while (ss == SEC_I_CONTINUE_NEEDED || ss == SEC_E_INCOMPLETE_MESSAGE || ss == SEC_I_INCOMPLETE_CREDENTIALS) {
        int r;
        if (c->in_len == 0 || ss == SEC_E_INCOMPLETE_MESSAGE) {
            if (c->in_len >= TLS_BUF_SZ) return 0;
            r = recv(c->sock, (char *)(c->in_buf + c->in_len), (int)(TLS_BUF_SZ - c->in_len), 0);
            if (r <= 0) return 0;
            c->in_len += (u32)r;
        }

        in_b[0].BufferType = SECBUFFER_TOKEN;
        in_b[0].cbBuffer = c->in_len;
        in_b[0].pvBuffer = c->in_buf;
        in_b[1].BufferType = SECBUFFER_EMPTY;
        in_b[1].cbBuffer = 0;
        in_b[1].pvBuffer = NULL;
        in_desc.ulVersion = SECBUFFER_VERSION;
        in_desc.cBuffers = 2;
        in_desc.pBuffers = in_b;

        out_b[0].BufferType = SECBUFFER_TOKEN;
        out_b[0].cbBuffer = 0;
        out_b[0].pvBuffer = NULL;
        out_desc.ulVersion = SECBUFFER_VERSION;
        out_desc.cBuffers = 1;
        out_desc.pBuffers = out_b;

        ss = AcceptSecurityContext(
            &g_tls_cred,
            first ? NULL : &c->ctx,
            &in_desc,
            ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT |
            ASC_REQ_CONFIDENTIALITY | ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_STREAM,
            SECURITY_NATIVE_DREP,
            &c->ctx,
            &out_desc,
            &ctx_attr,
            &ts);
        first = 0;
        if (ss == SEC_E_OK || ss == SEC_I_CONTINUE_NEEDED || !FAILED(ss)) {
            c->has_ctx = 1;
        }
        if (out_b[0].cbBuffer > 0 && out_b[0].pvBuffer) {
            int ok = sock_send_all(c->sock, (const char *)out_b[0].pvBuffer, (int)out_b[0].cbBuffer);
            FreeContextBuffer(out_b[0].pvBuffer);
            if (!ok) return 0;
        }
        if (ss == SEC_E_INCOMPLETE_MESSAGE) {
            continue;
        }
        if (in_b[1].BufferType == SECBUFFER_EXTRA && in_b[1].cbBuffer > 0) {
            u32 extra = in_b[1].cbBuffer;
            u32 off = c->in_len - extra;
            memcpy(c->in_buf, c->in_buf + off, extra);
            c->in_len = extra;
        } else {
            c->in_len = 0;
        }
        if (ss == SEC_E_OK) {
            ss = QueryContextAttributesA(&c->ctx, SECPKG_ATTR_STREAM_SIZES, &c->sizes);
            if (ss != SEC_E_OK) return 0;
            c->enc_cap = c->sizes.cbHeader + c->sizes.cbMaximumMessage + c->sizes.cbTrailer;
            c->enc_buf = (u8 *)halloc(c->enc_cap);
            return c->enc_buf != NULL;
        }
        if (FAILED(ss)) {
            log_kv_hex32("ERROR: AcceptSecurityContext failed, status=", (u32)ss);
            return 0;
        }
    }
    return 0;
}

static int conn_recv(Conn *c, char *buf, int cap) {
    if (!c->is_tls) {
        return recv(c->sock, buf, cap, 0);
    }
    if (c->dec_pos < c->dec_len) {
        int n = (int)(c->dec_len - c->dec_pos);
        if (n > cap) n = cap;
        memcpy(buf, c->dec_buf + c->dec_pos, (size_t)n);
        c->dec_pos += (u32)n;
        return n;
    }
    if (c->eof) return 0;
    c->dec_pos = 0;
    c->dec_len = 0;
    for (;;) {
        SecBuffer b[4];
        SecBufferDesc desc;
        SECURITY_STATUS ss;
        int i;
        if (c->in_len > 0) {
            b[0].BufferType = SECBUFFER_DATA; b[0].cbBuffer = c->in_len; b[0].pvBuffer = c->in_buf;
            b[1].BufferType = SECBUFFER_EMPTY; b[1].cbBuffer = 0; b[1].pvBuffer = NULL;
            b[2].BufferType = SECBUFFER_EMPTY; b[2].cbBuffer = 0; b[2].pvBuffer = NULL;
            b[3].BufferType = SECBUFFER_EMPTY; b[3].cbBuffer = 0; b[3].pvBuffer = NULL;
            desc.ulVersion = SECBUFFER_VERSION; desc.cBuffers = 4; desc.pBuffers = b;
            ss = DecryptMessage(&c->ctx, &desc, 0, NULL);
            if (ss == SEC_E_OK || ss == SEC_I_CONTEXT_EXPIRED) {
                const u8 *data_ptr = NULL;
                u32 data_len = 0;
                const u8 *extra_ptr = NULL;
                u32 extra_len = 0;
                for (i = 0; i < 4; i++) {
                    if (b[i].BufferType == SECBUFFER_DATA) {
                        data_ptr = (const u8 *)b[i].pvBuffer;
                        data_len = b[i].cbBuffer;
                    } else if (b[i].BufferType == SECBUFFER_EXTRA) {
                        extra_ptr = (const u8 *)b[i].pvBuffer;
                        extra_len = b[i].cbBuffer;
                    }
                }
                if (data_len > 0 && data_ptr) {
                    if (data_len > TLS_BUF_SZ) data_len = TLS_BUF_SZ;
                    memcpy(c->dec_buf, data_ptr, data_len);
                    c->dec_len = data_len;
                }
                if (extra_len > 0 && extra_ptr) {
                    memcpy(c->in_buf, extra_ptr, extra_len);
                    c->in_len = extra_len;
                } else {
                    c->in_len = 0;
                }
                if (ss == SEC_I_CONTEXT_EXPIRED) c->eof = 1;
                if (c->dec_len > 0) {
                    int n = (int)c->dec_len;
                    if (n > cap) n = cap;
                    memcpy(buf, c->dec_buf, (size_t)n);
                    c->dec_pos = (u32)n;
                    return n;
                }
                if (c->eof) return 0;
                continue;
            }
            if (ss != SEC_E_INCOMPLETE_MESSAGE) {
                return -1;
            }
        }
        if (c->in_len >= TLS_BUF_SZ) return -1;
        {
            int r = recv(c->sock, (char *)(c->in_buf + c->in_len), (int)(TLS_BUF_SZ - c->in_len), 0);
            if (r <= 0) { c->eof = 1; return 0; }
            c->in_len += (u32)r;
        }
    }
}

static int conn_send_all(Conn *c, const char *buf, int len) {
    int off = 0;
    if (!c->is_tls) return sock_send_all(c->sock, buf, len);
    while (off < len) {
        u32 chunk = (u32)(len - off);
        SecBuffer b[4];
        SecBufferDesc desc;
        SECURITY_STATUS ss;
        if (chunk > c->sizes.cbMaximumMessage) chunk = c->sizes.cbMaximumMessage;
        memcpy(c->enc_buf + c->sizes.cbHeader, buf + off, chunk);
        b[0].BufferType = SECBUFFER_STREAM_HEADER;
        b[0].cbBuffer = c->sizes.cbHeader;
        b[0].pvBuffer = c->enc_buf;
        b[1].BufferType = SECBUFFER_DATA;
        b[1].cbBuffer = chunk;
        b[1].pvBuffer = c->enc_buf + c->sizes.cbHeader;
        b[2].BufferType = SECBUFFER_STREAM_TRAILER;
        b[2].cbBuffer = c->sizes.cbTrailer;
        b[2].pvBuffer = c->enc_buf + c->sizes.cbHeader + chunk;
        b[3].BufferType = SECBUFFER_EMPTY;
        b[3].cbBuffer = 0;
        b[3].pvBuffer = NULL;
        desc.ulVersion = SECBUFFER_VERSION;
        desc.cBuffers = 4;
        desc.pBuffers = b;
        ss = EncryptMessage(&c->ctx, 0, &desc, 0);
        if (ss != SEC_E_OK) return 0;
        if (!sock_send_all(c->sock, (const char *)c->enc_buf,
                           (int)(b[0].cbBuffer + b[1].cbBuffer + b[2].cbBuffer))) {
            return 0;
        }
        off += (int)chunk;
    }
    return 1;
}

static void conn_close(Conn *c) {
    if (c->is_tls && c->has_ctx) {
        DeleteSecurityContext(&c->ctx);
        c->has_ctx = 0;
    }
    if (c->sock != INVALID_SOCKET) {
        closesocket(c->sock);
        c->sock = INVALID_SOCKET;
    }
    hfree(c->in_buf);
    hfree(c->dec_buf);
    hfree(c->enc_buf);
}

/* ── Persistent Card Storage (D:\gc-server\cards\<card_no>\) ────────────── */

static void ensure_card_dir(const char *card_id, char out_dir[MAX_PATH]) {
    char cards_root[MAX_PATH];
    build_path(cards_root, g_data_dir, "cards");
    CreateDirectoryA(cards_root, NULL);
    build_path(out_dir, cards_root, card_id);
    CreateDirectoryA(out_dir, NULL);
}

static u32 read_playcount(const char *card_id) {
    char dir[MAX_PATH], path[MAX_PATH];
    u32 len = 0, v = 0;
    u8 *buf;
    build_path(dir, g_data_dir, "cards");
    build_path(path, dir, card_id);
    str_cat(path, sizeof(path), "\\playcount.txt");
    buf = read_file_all(path, &len);
    if (buf) {
        v = parse_u32((const char *)buf);
        hfree(buf);
    }
    return v;
}

static void inc_playcount(const char *card_id) {
    char dir[MAX_PATH], path[MAX_PATH], num[16];
    u32 v = read_playcount(card_id) + 1u;
    ensure_card_dir(card_id, dir);
    build_path(path, dir, "playcount.txt");
    fmt_u32(num, sizeof(num), v);
    write_file_all(path, num, (u32)str_len(num));
}

static void save_card_xml(const char *card_id, const char *xml_data, int is_register) {
    char dir[MAX_PATH], path[MAX_PATH];
    char player_name[128], score_i1[32], fcol1[32], fcol2[32], fcol3[32], achieve[128];
    char created[32], modified[32];
    DynBuf db;

    ensure_card_dir(card_id, dir);
    build_path(path, dir, "card.xml");
    now_str(modified);
    str_copy(created, sizeof(created), modified);

    if (!is_register) {
        u32 olen = 0;
        u8 *old = read_file_all(path, &olen);
        if (old) {
            xml_get_tag((const char *)old, "created", created, sizeof(created));
            hfree(old);
            if (!created[0]) str_copy(created, sizeof(created), modified);
        }
    }

    if (!xml_get_tag(xml_data, "player_name", player_name, sizeof(player_name))) str_copy(player_name, sizeof(player_name), "PLAYER");
    if (!xml_get_tag(xml_data, "score_i1", score_i1, sizeof(score_i1))) str_copy(score_i1, sizeof(score_i1), "0");
    if (!xml_get_tag(xml_data, "fcol1", fcol1, sizeof(fcol1))) str_copy(fcol1, sizeof(fcol1), "0");
    if (!xml_get_tag(xml_data, "fcol2", fcol2, sizeof(fcol2))) str_copy(fcol2, sizeof(fcol2), "0");
    if (!xml_get_tag(xml_data, "fcol3", fcol3, sizeof(fcol3))) str_copy(fcol3, sizeof(fcol3), "0");
    if (!xml_get_tag(xml_data, "achieve_status", achieve, sizeof(achieve))) achieve[0] = '\0';

    if (!db_init(&db, 1024)) return;
    db_str(&db, "<card>");
    db_str(&db, "<card_id>"); db_xml_esc(&db, card_id); db_str(&db, "</card_id>");
    db_str(&db, "<player_name>"); db_xml_esc(&db, player_name); db_str(&db, "</player_name>");
    db_str(&db, "<score_i1>"); db_xml_esc(&db, score_i1); db_str(&db, "</score_i1>");
    db_str(&db, "<fcol1>"); db_xml_esc(&db, fcol1); db_str(&db, "</fcol1>");
    db_str(&db, "<fcol2>"); db_xml_esc(&db, fcol2); db_str(&db, "</fcol2>");
    db_str(&db, "<fcol3>"); db_xml_esc(&db, fcol3); db_str(&db, "</fcol3>");
    db_str(&db, "<achieve_status>"); db_xml_esc(&db, achieve); db_str(&db, "</achieve_status>");
    db_str(&db, "<created>"); db_str(&db, created); db_str(&db, "</created>");
    db_str(&db, "<modified>"); db_str(&db, modified); db_str(&db, "</modified>");
    db_str(&db, "</card>");
    write_file_all(path, db.data, db.len);
    db_free(&db);
}

/* TSV line format: 15 fields separated by '\t' */
static int split_tsv(const char *line, char fields[15][32]) {
    int f = 0, i = 0;
    const char *p = line;
    for (i = 0; i < 15; i++) fields[i][0] = '\0';
    while (*p && *p != '\r' && *p != '\n' && f < 15) {
        int o = 0;
        while (*p && *p != '\t' && *p != '\r' && *p != '\n') {
            if (o < 31) fields[f][o++] = *p;
            p++;
        }
        fields[f][o] = '\0';
        f++;
        if (*p == '\t') p++;
    }
    return f;
}

static void append_detail_xml(DynBuf *db, const char *card_id, int id_attr, char f[15][32]) {
    if (id_attr >= 0) {
        db_str(db, "<record id=\""); db_u32(db, (u32)id_attr); db_str(db, "\">");
    } else {
        db_str(db, "<card_detail>");
    }
    db_str(db, "<card_id>"); db_xml_esc(db, card_id); db_str(db, "</card_id>");
    db_str(db, "<pcol1>"); db_str(db, f[0][0] ? f[0] : "0"); db_str(db, "</pcol1>");
    db_str(db, "<pcol2>"); db_str(db, f[1][0] ? f[1] : "0"); db_str(db, "</pcol2>");
    db_str(db, "<pcol3>"); db_str(db, f[2][0] ? f[2] : "0"); db_str(db, "</pcol3>");
    db_str(db, "<score_i1>"); db_str(db, f[3][0] ? f[3] : "0"); db_str(db, "</score_i1>");
    db_str(db, "<score_ui1>"); db_str(db, f[4][0] ? f[4] : "0"); db_str(db, "</score_ui1>");
    db_str(db, "<score_ui2>"); db_str(db, f[5][0] ? f[5] : "0"); db_str(db, "</score_ui2>");
    db_str(db, "<score_ui3>"); db_str(db, f[6][0] ? f[6] : "0"); db_str(db, "</score_ui3>");
    db_str(db, "<score_ui4>"); db_str(db, f[7][0] ? f[7] : "0"); db_str(db, "</score_ui4>");
    db_str(db, "<score_ui5>"); db_str(db, f[8][0] ? f[8] : "0"); db_str(db, "</score_ui5>");
    db_str(db, "<score_ui6>"); db_str(db, f[9][0] ? f[9] : "0"); db_str(db, "</score_ui6>");
    db_str(db, "<score_bi1>"); db_str(db, f[10][0] ? f[10] : "0"); db_str(db, "</score_bi1>");
    db_str(db, "<fcol1>"); db_str(db, f[11][0] ? f[11] : "0"); db_str(db, "</fcol1>");
    db_str(db, "<fcol2>"); db_str(db, f[12][0] ? f[12] : "0"); db_str(db, "</fcol2>");
    db_str(db, "<fcol3>"); db_str(db, f[13][0] ? f[13] : "0"); db_str(db, "</fcol3>");
    db_str(db, "<last_play_tenpo_id>"); db_str(db, f[14][0] ? f[14] : "1337"); db_str(db, "</last_play_tenpo_id>");
    if (id_attr >= 0) db_str(db, "</record>");
    else db_str(db, "</card_detail>");
}

static void upsert_card_detail(const char *card_id, const char *tenpo_id, const char *xml_data) {
    static const char *TAGS[15] = {
        "pcol1","pcol2","pcol3","score_i1",
        "score_ui1","score_ui2","score_ui3","score_ui4","score_ui5","score_ui6",
        "score_bi1","fcol1","fcol2","fcol3","last_play_tenpo_id"
    };
    char dir[MAX_PATH], path[MAX_PATH];
    char nf[15][32];
    char of[15][32];
    u32 olen = 0;
    u8 *old;
    DynBuf out;
    int i, replaced = 0;

    for (i = 0; i < 15; i++) {
        if (!xml_get_tag(xml_data, TAGS[i], nf[i], 32)) {
            if (i == 14) str_copy(nf[i], 32, tenpo_id[0] ? tenpo_id : "1337");
            else str_copy(nf[i], 32, "0");
        }
    }

    ensure_card_dir(card_id, dir);
    build_path(path, dir, "details.txt");
    if (!db_init(&out, 4096)) return;
    old = read_file_all(path, &olen);
    if (old) {
        const char *p = (const char *)old;
        while (*p) {
            const char *eol = p;
            while (*eol && *eol != '\n') eol++;
            if (eol > p) {
                if (split_tsv(p, of) >= 3 &&
                    str_eq(of[0], nf[0]) && str_eq(of[1], nf[1]) && str_eq(of[2], nf[2])) {
                    for (i = 0; i < 15; i++) {
                        if (i > 0) db_ch(&out, '\t');
                        db_str(&out, nf[i]);
                    }
                    db_ch(&out, '\n');
                    replaced = 1;
                } else {
                    const char *end = eol;
                    if (end > p && *(end - 1) == '\r') end--;
                    db_append_n(&out, p, (u32)(end - p));
                    db_ch(&out, '\n');
                }
            }
            p = (*eol == '\n') ? (eol + 1) : eol;
        }
        hfree(old);
    }
    if (!replaced) {
        for (i = 0; i < 15; i++) {
            if (i > 0) db_ch(&out, '\t');
            db_str(&out, nf[i]);
        }
        db_ch(&out, '\n');
    }
    write_file_all(path, out.data, out.len);
    db_free(&out);
}

static void save_bdata(const char *card_id, const char *xml_data) {
    char dir[MAX_PATH], path[MAX_PATH], sz_str[32];
    char *bdata = (char *)halloc(65536);
    DynBuf out;
    if (!bdata) return;
    xml_get_tag(xml_data, "bdata", bdata, 65536);
    if (!xml_get_tag(xml_data, "bdata_size", sz_str, sizeof(sz_str))) {
        fmt_u32(sz_str, sizeof(sz_str), (u32)str_len(bdata));
    }
    ensure_card_dir(card_id, dir);
    build_path(path, dir, "bdata.txt");
    if (db_init(&out, (u32)str_len(bdata) + 64u)) {
        db_str(&out, sz_str);
        db_ch(&out, '\n');
        db_str(&out, bdata);
        write_file_all(path, out.data, out.len);
        db_free(&out);
    }
    hfree(bdata);
}

/* ── HTTP Request Dispatch (Groove Coaster 4.74 NESYS endpoints) ────────── */

static void build_unlocked_list(DynBuf *body, const char *card_id,
                                const char *root_tag, const char *id_tag, u32 count) {
    u32 i;
    db_str(body, "1\n1,1\n<root><"); db_str(body, root_tag); db_str(body, ">");
    for (i = 0; i < count; i++) {
        db_str(body, "<record id=\""); db_u32(body, i); db_str(body, "\">");
        db_str(body, "<card_id>"); db_xml_esc(body, card_id); db_str(body, "</card_id>");
        db_str(body, "<"); db_str(body, id_tag); db_str(body, ">"); db_u32(body, i);
        db_str(body, "</"); db_str(body, id_tag); db_str(body, ">");
        db_str(body, "<created>2000-01-01 00:00:00</created>");
        db_str(body, "<modified>2000-01-01 00:00:00</modified>");
        db_str(body, "<new_flag>0</new_flag><use_flag>1</use_flag></record>");
    }
    db_str(body, "</"); db_str(body, root_tag); db_str(body, "></root>");
}

static int is_tutorial_music_id(u32 id) {
    return (id == 120u || id == 950u || id == 951u || id == 952u);
}

static void build_music_list(DynBuf *body, u32 max_id) {
    u32 i, idx = 0;
    db_str(body, "1\n1,1\n<root><music>");
    for (i = 1; i <= max_id; i++) {
        if (is_tutorial_music_id(i)) continue;
        db_str(body, "<record id=\""); db_u32(body, idx++); db_str(body, "\">");
        db_str(body, "<music_id>"); db_u32(body, i); db_str(body, "</music_id>");
        db_str(body, "<title></title><artist></artist>");
        db_str(body, "<release_date>2000-01-01 08:00:00</release_date>");
        db_str(body, "<end_date>2035-01-01 08:00:00</end_date>");
        db_str(body, "<new_flag>0</new_flag><use_flag>1</use_flag><calc_flag>1</calc_flag></record>");
    }
    db_str(body, "</music></root>");
}

static void build_music_flag_list(DynBuf *body, const char *root_tag, u32 max_id) {
    u32 i, idx = 0;
    db_str(body, "1\n1,1\n<root><"); db_str(body, root_tag); db_str(body, ">");
    for (i = 1; i <= max_id; i++) {
        if (is_tutorial_music_id(i)) continue;
        db_str(body, "<record id=\""); db_u32(body, idx++); db_str(body, "\">");
        db_str(body, "<music_id>"); db_u32(body, i); db_str(body, "</music_id>");
        db_str(body, "<use_flag>1</use_flag></record>");
    }
    db_str(body, "</"); db_str(body, root_tag); db_str(body, "></root>");
}

typedef struct {
    u32 reward_id;
    u32 reward_type; /* Music=0, Item=1, Avatar=2, Navigator=7, Coin=8 */
    u32 target_id;
    u32 target_num;
    u32 key_num;
} UnlockRewardDef;

static const UnlockRewardDef UNLOCK_REWARDS[53] = {
    {  1, 1,   1, 1, 1 }, {  3, 2,  11, 1, 1 }, {  4, 7,  11, 1, 1 }, {  5, 8,   1, 1, 1 },
    {  6, 0, 464, 1, 1 }, {  7, 0, 498, 1, 1 }, {  8, 0, 551, 1, 1 }, {  9, 0, 561, 1, 1 },
    { 10, 0, 565, 1, 1 }, { 11, 0, 615, 1, 1 }, { 12, 0, 471, 1, 1 }, { 13, 0, 676, 1, 1 },
    { 14, 0, 659, 1, 1 }, { 15, 0, 291, 1, 1 }, { 16, 0, 371, 1, 1 }, { 17, 0, 494, 1, 1 },
    { 18, 0, 520, 1, 1 }, { 19, 0, 558, 1, 1 }, { 20, 0, 577, 1, 1 }, { 21, 0, 583, 1, 1 },
    { 22, 0, 666, 1, 1 }, { 23, 0, 612, 1, 1 }, { 24, 0, 697, 1, 1 }, { 25, 0, 321, 1, 1 },
    { 26, 0,  78, 1, 1 }, { 27, 0, 668, 1, 1 }, { 28, 0, 685, 1, 1 }, { 29, 0, 686, 1, 1 },
    { 30, 0, 700, 1, 1 }, { 31, 0,  11, 1, 1 }, { 32, 0,  13, 1, 1 }, { 33, 0, 149, 1, 1 },
    { 34, 0, 273, 1, 1 }, { 35, 0, 320, 1, 1 }, { 36, 0, 378, 1, 1 }, { 37, 0, 384, 1, 1 },
    { 38, 0, 622, 1, 1 }, { 39, 0, 475, 1, 1 }, { 40, 0, 492, 1, 1 }, { 41, 0, 570, 1, 1 },
    { 42, 0, 548, 1, 1 }, { 43, 0, 672, 1, 1 }, { 44, 0, 632, 1, 1 }, { 45, 0, 670, 1, 1 },
    { 46, 0, 680, 1, 1 }, { 47, 0, 682, 1, 1 }, { 48, 0, 701, 1, 1 }, { 49, 0, 711, 1, 1 },
    { 50, 0, 720, 1, 1 }, { 51, 0, 749, 1, 1 }, { 52, 0, 875, 1, 1 }, { 53, 0, 876, 1, 1 },
    { 54, 0, 877, 1, 1 }
};

static void build_unlock_reward_list(DynBuf *body, const char *card_id) {
    u32 i;
    db_str(body, "1\n1,1\n<root><unlock_reward>");
    for (i = 0; i < 53u; i++) {
        const UnlockRewardDef *r = &UNLOCK_REWARDS[i];
        db_str(body, "<record id=\""); db_u32(body, i); db_str(body, "\">");
        db_str(body, "<card_id>"); db_xml_esc(body, card_id); db_str(body, "</card_id>");
        db_str(body, "<reward_id>"); db_u32(body, r->reward_id); db_str(body, "</reward_id>");
        db_str(body, "<reward_type>"); db_u32(body, r->reward_type); db_str(body, "</reward_type>");
        db_str(body, "<open_date>2000-01-01</open_date><close_date>2035-01-01</close_date>");
        db_str(body, "<open_time>00:00:01</open_time><close_time>23:59:59</close_time>");
        db_str(body, "<target_id>"); db_u32(body, r->target_id); db_str(body, "</target_id>");
        db_str(body, "<target_num>"); db_u32(body, r->target_num); db_str(body, "</target_num>");
        db_str(body, "<key_num>"); db_u32(body, r->key_num); db_str(body, "</key_num>");
        db_str(body, "<display_flag>1</display_flag><use_flag>1</use_flag><limited_flag>0</limited_flag>");
        db_str(body, "<open_unixtime>946684801</open_unixtime><close_unixtime>2051308799</close_unixtime>");
        db_str(body, "<created>2000-01-01 08:00:00</created><modified>2000-01-01 08:00:00</modified>");
        db_str(body, "</record>");
    }
    db_str(body, "</unlock_reward></root>");
}

static void build_unlock_keynum_list(DynBuf *body, const char *card_id) {
    u32 i;
    db_str(body, "1\n1,1\n<root><unlock_keynum>");
    for (i = 0; i < 53u; i++) {
        const UnlockRewardDef *r = &UNLOCK_REWARDS[i];
        db_str(body, "<record id=\""); db_u32(body, i); db_str(body, "\">");
        db_str(body, "<card_id>"); db_xml_esc(body, card_id); db_str(body, "</card_id>");
        db_str(body, "<reward_id>"); db_u32(body, r->reward_id); db_str(body, "</reward_id>");
        db_str(body, "<key_num>0</key_num><reward_count>0</reward_count>");
        db_str(body, "<expired_flag>0</expired_flag><use_flag>1</use_flag><cash_flag>0</cash_flag>");
        db_str(body, "<created>2000-01-01 08:00:00</created><modified>2000-01-01 08:00:00</modified>");
        db_str(body, "</record>");
    }
    db_str(body, "</unlock_keynum></root>");
}

static void handle_cardn(const char *form, DynBuf *body) {
    char mac[64], cmd_s[16], type_s[16], card_raw[64], card_id[32], tenpo[32];
    char *data = NULL;
    u32 cmd, req_type;
    int form_len = str_len(form);

    data = (char *)halloc((u32)form_len + 64u);
    if (!data) { db_str(body, "9999\nOut of memory"); return; }

    get_param(form, "mac_addr", mac, sizeof(mac));
    get_param(form, "cmd_str", cmd_s, sizeof(cmd_s));
    get_param(form, "type", type_s, sizeof(type_s));
    get_param(form, "card_no", card_raw, sizeof(card_raw));
    get_param(form, "tenpo_id", tenpo, sizeof(tenpo));
    get_param(form, "data", data, form_len + 64);
    if (!tenpo[0]) str_copy(tenpo, sizeof(tenpo), "1337");
    sanitize_card_id(card_raw, card_id);

    cmd = parse_u32(cmd_s);
    req_type = parse_u32(type_s);

    {
        char logb[256];
        str_copy(logb, sizeof(logb), "cardn.cgi cmd=");
        str_cat(logb, sizeof(logb), cmd_s);
        str_cat(logb, sizeof(logb), " type=");
        str_cat(logb, sizeof(logb), type_s);
        str_cat(logb, sizeof(logb), " card=");
        str_cat(logb, sizeof(logb), card_id);
        log_msg(logb);
    }

    EnterCriticalSection(&g_db_cs);

    if (cmd == 1536u) {
        /* ReissueRequest */
        db_str(body, "27\nNot reissue");
    } else if (cmd == 512u) {
        /* RegisterRequest */
        save_card_xml(card_id, data, 1);
        db_str(body, "1\n1,1\n");
        db_str(body, data);
    } else {
        switch (req_type) {
        case 401u: /* GetSession */
        case 402u: /* StartSession */
            db_str(body, "1\n1,1\n<root><session><card_id>");
            db_xml_esc(body, card_id);
            db_str(body, "</card_id><mac_addr>");
            db_xml_esc(body, mac[0] ? mac : "000000000000");
            db_str(body, "</mac_addr><session_id>12345678901234567890123456789012</session_id>"
                         "<expires>9999</expires><player_id>1</player_id></session></root>");
            break;

        case 259u: { /* ReadCard */
            char dir[MAX_PATH], path[MAX_PATH];
            u32 len = 0;
            u8 *xml;
            build_path(dir, g_data_dir, "cards");
            build_path(path, dir, card_id);
            str_cat(path, sizeof(path), "\\card.xml");
            xml = read_file_all(path, &len);
            if (!xml) {
                db_str(body, "23\nCard not registered");
            } else {
                db_str(body, "1\n1,1\n<root>");
                db_append_n(body, (const char *)xml, len);
                db_str(body, "</root>");
                hfree(xml);
            }
            break;
        }

        case 260u: { /* ReadCardDetail */
            char p1[32], p2[32], p3[32], dir[MAX_PATH], path[MAX_PATH];
            char f[15][32];
            u32 len = 0;
            u8 *tsv;
            int found = 0, i;
            if (!xml_get_tag(data, "pcol1", p1, sizeof(p1))) str_copy(p1, sizeof(p1), "0");
            if (!xml_get_tag(data, "pcol2", p2, sizeof(p2))) str_copy(p2, sizeof(p2), "0");
            if (!xml_get_tag(data, "pcol3", p3, sizeof(p3))) str_copy(p3, sizeof(p3), "0");
            for (i = 0; i < 15; i++) f[i][0] = '\0';
            build_path(dir, g_data_dir, "cards");
            build_path(path, dir, card_id);
            str_cat(path, sizeof(path), "\\details.txt");
            tsv = read_file_all(path, &len);
            if (tsv) {
                const char *p = (const char *)tsv;
                while (*p) {
                    const char *eol = p;
                    while (*eol && *eol != '\n') eol++;
                    if (eol > p && split_tsv(p, f) >= 3 &&
                        str_eq(f[0], p1) && str_eq(f[1], p2) && str_eq(f[2], p3)) {
                        found = 1;
                        break;
                    }
                    p = (*eol == '\n') ? (eol + 1) : eol;
                }
                hfree(tsv);
            }
            if (!found) {
                for (i = 0; i < 15; i++) str_copy(f[i], 32, (i == 14) ? "1337" : "0");
                str_copy(f[0], 32, p1); str_copy(f[1], 32, p2); str_copy(f[2], 32, p3);
            }
            db_str(body, "1\n1,1\n<root>");
            append_detail_xml(body, card_id, -1, f);
            db_str(body, "</root>");
            break;
        }

        case 261u: { /* ReadCardDetails */
            char dir[MAX_PATH], path[MAX_PATH], f[15][32];
            u32 len = 0;
            u8 *tsv;
            int idx = 0;
            build_path(dir, g_data_dir, "cards");
            build_path(path, dir, card_id);
            str_cat(path, sizeof(path), "\\details.txt");
            tsv = read_file_all(path, &len);
            if (!tsv || len == 0) {
                hfree(tsv);
                db_str(body, "1\n1,1\n<root><card_detail/></root>");
            } else {
                const char *p = (const char *)tsv;
                db_str(body, "1\n1,1\n<root><card_detail>");
                while (*p) {
                    const char *eol = p;
                    while (*eol && *eol != '\n') eol++;
                    if (eol > p && split_tsv(p, f) >= 3) {
                        append_detail_xml(body, card_id, idx++, f);
                    }
                    p = (*eol == '\n') ? (eol + 1) : eol;
                }
                db_str(body, "</card_detail></root>");
                hfree(tsv);
            }
            break;
        }

        case 264u: { /* ReadCardBData */
            char dir[MAX_PATH], path[MAX_PATH];
            u32 len = 0;
            u8 *raw;
            build_path(dir, g_data_dir, "cards");
            build_path(path, dir, card_id);
            str_cat(path, sizeof(path), "\\bdata.txt");
            raw = read_file_all(path, &len);
            if (!raw) {
                db_str(body, "1\n1,1\n<root><card_bdata><card_id>");
                db_xml_esc(body, card_id);
                db_str(body, "</card_id><bdata></bdata><bdata_size>0</bdata_size></card_bdata></root>");
            } else {
                const char *nl = str_find((const char *)raw, "\n");
                db_str(body, "1\n1,1\n<root><card_bdata><card_id>");
                db_xml_esc(body, card_id);
                db_str(body, "</card_id><bdata>");
                if (nl) db_str(body, nl + 1);
                db_str(body, "</bdata><bdata_size>");
                if (nl) db_append_n(body, (const char *)raw, (u32)(nl - (const char *)raw));
                else db_str(body, "0");
                db_str(body, "</bdata_size></card_bdata></root>");
                hfree(raw);
            }
            break;
        }

        case 418u:  build_unlocked_list(body, card_id, "avatar", "avatar_id", 377u); break;
        case 420u:  build_unlocked_list(body, card_id, "item", "item_id", 21u); break;
        case 422u:  build_unlocked_list(body, card_id, "skin", "skin_id", 21u); break;
        case 424u:  build_unlocked_list(body, card_id, "title", "title_id", 5685u); break;
        case 443u:  build_unlocked_list(body, card_id, "navigator", "navigator_id", 126u); break;
        case 8458u: build_unlocked_list(body, card_id, "sound_effect", "sound_effect_id", 26u); break;

        case 428u:  build_music_list(body, 1000u); break;
        case 465u:  build_music_flag_list(body, "music_extra", 1000u); break;
        case 467u:  build_music_flag_list(body, "music_aou", 1000u); break;

        case 468u: /* ReadCoin */
            db_str(body, "1\n1,1\n<root><coin><card_id>");
            db_xml_esc(body, card_id);
            db_str(body, "</card_id><current>9999</current><total>9999</total><monthly>9999</monthly>"
                         "<created>2000-01-01 00:00:00</created><modified>2000-01-01 00:00:00</modified>"
                         "</coin></root>");
            break;

        case 8468u: /* ReadTotalTrophy */
            db_str(body, "1\n1,1\n<root><total_trophy><card_id>");
            db_xml_esc(body, card_id);
            db_str(body, "</card_id><total_trophy_num>0</total_trophy_num></total_trophy></root>");
            break;

        case 441u:  db_str(body, "1\n1,1\n<root><event_reward/></root>"); break;
        case 507u:  build_unlock_reward_list(body, card_id); break;
        case 509u:  build_unlock_keynum_list(body, card_id); break;
        case 8461u: db_str(body, "1\n1,1\n<root><get_message/></root>"); break;
        case 8465u: db_str(body, "1\n1,1\n<root><cond/></root>"); break;

        case 771u: /* WriteCard */
            save_card_xml(card_id, data, 0);
            inc_playcount(card_id);
            db_str(body, "1\n1,1\n");
            db_str(body, data);
            break;

        case 772u: /* WriteCardDetail */
            upsert_card_detail(card_id, tenpo, data);
            db_str(body, "1\n1,1\n");
            db_str(body, data);
            break;

        case 776u: /* WriteCardBData */
            save_bdata(card_id, data);
            db_str(body, "1\n1,1\n");
            db_str(body, data);
            break;

        default:
            /* Other Write* and unhandled reads */
            db_str(body, "1\n1,1\n");
            db_str(body, data);
            break;
        }
    }

    LeaveCriticalSection(&g_db_cs);
    hfree(data);
}

static void handle_http_conn(Conn *c) {
    char *req_buf = (char *)halloc(65536u);
    u32 req_len = 0, req_cap = 65536u;
    const char *hdr_end = NULL;
    u32 hdr_len = 0, content_len = 0;
    char method[16], target[512], path[256], query[512], host[128];
    const char *body_in = "";
    DynBuf resp_hdr, resp_body;
    int status = 200;
    const char *status_text = "OK";
    const char *ctype = "text/plain";

    if (!req_buf) return;
    if (!db_init(&resp_hdr, 512) || !db_init(&resp_body, 4096)) {
        db_free(&resp_hdr); db_free(&resp_body); hfree(req_buf); return;
    }

    /* Read headers */
    for (;;) {
        int r;
        if (req_len + 1024u >= req_cap) break;
        r = conn_recv(c, req_buf + req_len, (int)(req_cap - req_len - 1u));
        if (r <= 0) break;
        req_len += (u32)r;
        req_buf[req_len] = '\0';
        hdr_end = str_find(req_buf, "\r\n\r\n");
        if (hdr_end) { hdr_len = (u32)(hdr_end - req_buf) + 4u; break; }
    }
    if (!hdr_end) goto done;

    /* Parse request line */
    {
        const char *p = req_buf;
        int i = 0;
        while (*p && *p != ' ' && i < (int)sizeof(method) - 1) method[i++] = *p++;
        method[i] = '\0';
        while (*p == ' ') p++;
        i = 0;
        while (*p && *p != ' ' && *p != '\r' && *p != '\n' && i < (int)sizeof(target) - 1) target[i++] = *p++;
        target[i] = '\0';
    }

    /* Split path & query */
    {
        const char *q = str_find(target, "?");
        if (q) {
            int pl = (int)(q - target);
            if (pl >= (int)sizeof(path)) pl = sizeof(path) - 1;
            memcpy(path, target, (size_t)pl); path[pl] = '\0';
            str_copy(query, sizeof(query), q + 1);
        } else {
            str_copy(path, sizeof(path), target);
            query[0] = '\0';
        }
    }

    /* Parse Content-Length & Host headers */
    str_copy(host, sizeof(host), "127.0.0.1");
    {
        const char *p = req_buf;
        while (p < hdr_end) {
            const char *eol = p;
            while (eol < hdr_end && *eol != '\r' && *eol != '\n') eol++;
            if (str_starts_i(p, "content-length:")) {
                content_len = parse_u32(p + 15);
            } else if (str_starts_i(p, "host:")) {
                const char *v = p + 5;
                int i = 0;
                while (v < eol && (*v == ' ' || *v == '\t')) v++;
                while (v < eol && i < (int)sizeof(host) - 1) host[i++] = *v++;
                host[i] = '\0';
            }
            p = eol;
            while (p < hdr_end && (*p == '\r' || *p == '\n')) p++;
        }
    }

    /* Read remaining request body up to content_len (cap 2 MB) */
    if (content_len > 2u * 1024u * 1024u) content_len = 2u * 1024u * 1024u;
    if (hdr_len + content_len >= req_cap) {
        u32 ncap = hdr_len + content_len + 16u;
        char *nb = (char *)hrealloc(req_buf, ncap);
        if (nb) { req_buf = nb; req_cap = ncap; }
    }
    while (req_len < hdr_len + content_len) {
        int r = conn_recv(c, req_buf + req_len, (int)(hdr_len + content_len - req_len));
        if (r <= 0) break;
        req_len += (u32)r;
        req_buf[req_len] = '\0';
    }
    if (req_len > hdr_len) body_in = req_buf + hdr_len;

    /* Route endpoints */
    if (str_eq_i(path, "/alive/i.php")) {
        db_str(&resp_body, "REMOTE ADDRESS:127.0.0.1\nSERVER NAME:GCLocalServer\nSERVER ADDR:127.0.0.1");
    } else if (str_starts_i(path, "/alive/") && str_ends_i(path, "/Alive.txt")) {
        /* empty 200 OK */
    } else if (str_eq_i(path, "/server/cursel.php")) {
        db_str(&resp_body, "1\n");
    } else if (str_eq_i(path, "/server/gameinfo.php")) {
        db_str(&resp_body, "0\n3\n301000,test1\n302000,test2\n303000,test3");
    } else if (str_eq_i(path, "/server/certify.php")) {
        char gid[64], mac[64], rval[64], md[64], ticket[33];
        get_param(query, "gid", gid, sizeof(gid));
        get_param(query, "mac", mac, sizeof(mac));
        get_param(query, "r", rval, sizeof(rval));
        get_param(query, "md", md, sizeof(md));
        ctype = "text/plain; charset=shift_jis";
        if (!gid[0])      db_str(&resp_body, "error=0");
        else if (!mac[0]) db_str(&resp_body, "error=1");
        else if (!rval[0])db_str(&resp_body, "error=2");
        else if (!md[0])  db_str(&resp_body, "error=3");
        else {
            md5_hex(gid, ticket);
            db_str(&resp_body, "host=card_id=7020392000147361,relay_addr=127.0.0.1,relay_port=5108\n");
            db_str(&resp_body, "no=1337\nname=GCLocalServer\npref=nesys\naddr=Local\nx-next-time=15\n");
            db_str(&resp_body, "x-img=http://"); db_str(&resp_body, host); db_str(&resp_body, "/news.png\n");
            db_str(&resp_body, "x-ranking=http://"); db_str(&resp_body, host); db_str(&resp_body, "/ranking/ranking.php\n");
            db_str(&resp_body, "ticket="); db_str(&resp_body, ticket);
        }
    } else if (str_eq_i(path, "/server/data.php")) {
        db_str(&resp_body, "count=0\nnexttime=180");
    } else if (str_eq_i(path, "/service/option/PlayInfo.php")) {
        char card_raw[64], card_id[32];
        u32 cnt;
        get_param(query, "card_id", card_raw, sizeof(card_raw));
        sanitize_card_id(card_raw, card_id);
        cnt = read_playcount(card_id);
        db_str(&resp_body, "1\n"); db_u32(&resp_body, cnt);
    } else if (str_eq_i(path, "/service/incom/incom.php") ||
               str_eq_i(path, "/service/incom/incomALL.php") ||
               str_eq_i(path, "/service/incom/incomAAA.php")) {
        db_str(&resp_body, "1+1");
    } else if (str_eq_i(path, "/service/respone/respone.php")) {
        db_str(&resp_body, "1");
    } else if (str_eq_i(path, "/service/upload/upload.php")) {
        db_str(&resp_body, "1\nOK");
    } else if (str_eq_i(path, "/news.png")) {
        static const u8 NEWS_PNG[73] = {
            0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
            0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x10, 0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x91, 0x68,
            0x36, 0x00, 0x00, 0x00, 0x10, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0x60, 0x18, 0x05, 0xa3,
            0x60, 0x14, 0xc0, 0x00, 0x00, 0x03, 0x10, 0x00, 0x01, 0xd7, 0x2d, 0x84, 0x63, 0x00, 0x00, 0x00,
            0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
        };
        db_append_n(&resp_body, (const char *)NEWS_PNG, sizeof(NEWS_PNG));
        ctype = "image/png";
    } else if (str_eq_i(path, "/update/cgi/check.php")) {
        status = 404; status_text = "Not Found";
    } else if (str_eq_i(path, "/ranking/ranking.php")) {
        db_str(&resp_body, "1\n<root/>");
    } else if (str_eq_i(path, "/service/card/cardn.cgi")) {
        handle_cardn(body_in, &resp_body);
    } else {
        status = 404; status_text = "Not Found";
    }

    {
        char logb[512];
        str_copy(logb, sizeof(logb), c->is_tls ? "HTTPS " : "HTTP  ");
        str_cat(logb, sizeof(logb), method);
        str_cat(logb, sizeof(logb), " ");
        str_cat(logb, sizeof(logb), path);
        str_cat(logb, sizeof(logb), " -> ");
        {
            char n[16]; fmt_u32(n, sizeof(n), (u32)status);
            str_cat(logb, sizeof(logb), n);
        }
        log_msg(logb);
    }

    db_str(&resp_hdr, "HTTP/1.1 ");
    db_u32(&resp_hdr, (u32)status);
    db_ch(&resp_hdr, ' ');
    db_str(&resp_hdr, status_text);
    db_str(&resp_hdr, "\r\nContent-Type: ");
    db_str(&resp_hdr, ctype);
    db_str(&resp_hdr, "\r\nContent-Length: ");
    db_u32(&resp_hdr, resp_body.len);
    db_str(&resp_hdr, "\r\nConnection: close\r\n\r\n");

    conn_send_all(c, resp_hdr.data, (int)resp_hdr.len);
    if (resp_body.len > 0) conn_send_all(c, resp_body.data, (int)resp_body.len);

done:
    db_free(&resp_hdr);
    db_free(&resp_body);
    hfree(req_buf);
}

typedef struct {
    SOCKET sock;
    int    is_tls;
} ClientArg;

static DWORD WINAPI client_thread(LPVOID param) {
    ClientArg *arg = (ClientArg *)param;
    Conn c;
    DWORD to = 10000;
    memset(&c, 0, sizeof(c));
    c.sock = arg->sock;
    c.is_tls = arg->is_tls;
    hfree(arg);

    setsockopt(c.sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof(to));
    setsockopt(c.sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&to, sizeof(to));

    if (c.is_tls) {
        c.in_buf = (u8 *)halloc(TLS_BUF_SZ);
        c.dec_buf = (u8 *)halloc(TLS_BUF_SZ);
        if (!c.in_buf || !c.dec_buf || !tls_handshake(&c)) {
            log_msg("HTTPS handshake failed");
            conn_close(&c);
            return 0;
        }
    }
    handle_http_conn(&c);
    conn_close(&c);
    return 0;
}

typedef struct {
    u16 port;
    int is_tls;
} ListenArg;

static DWORD WINAPI listener_thread(LPVOID param) {
    ListenArg *la = (ListenArg *)param;
    u16 port = la->port;
    int is_tls = la->is_tls;
    SOCKET ls;
    struct sockaddr_in addr;
    int opt = 1;

    ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) {
        log_kv_u32("ERROR: socket() failed, err=", (u32)WSAGetLastError());
        return 1;
    }
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(ls, (struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR) {
        log_kv_u32("ERROR: bind() failed on port ", (u32)port);
        closesocket(ls);
        return 1;
    }
    if (listen(ls, 32) == SOCKET_ERROR) {
        log_kv_u32("ERROR: listen() failed on port ", (u32)port);
        closesocket(ls);
        return 1;
    }
    {
        char b[96], n[16];
        str_copy(b, sizeof(b), is_tls ? "listening HTTPS on 0.0.0.0:" : "listening HTTP  on 0.0.0.0:");
        fmt_u32(n, sizeof(n), (u32)port);
        str_cat(b, sizeof(b), n);
        log_msg(b);
    }

    for (;;) {
        SOCKET cs = accept(ls, NULL, NULL);
        if (cs == INVALID_SOCKET) {
            Sleep(50);
            continue;
        }
        {
            ClientArg *arg = (ClientArg *)halloc(sizeof(ClientArg));
            if (arg) {
                HANDLE th;
                arg->sock = cs;
                arg->is_tls = is_tls;
                th = CreateThread(NULL, 0, client_thread, arg, 0, NULL);
                if (th) CloseHandle(th);
                else { hfree(arg); closesocket(cs); }
            } else {
                closesocket(cs);
            }
        }
    }
}

/* ── Command-line tokenizer & Entry Point ───────────────────────────────── */

static const char *next_arg(const char *p, char *out, int cap) {
    int i = 0, quoted = 0;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) { out[0] = '\0'; return p; }
    while (*p) {
        if (*p == '"') { quoted = !quoted; p++; continue; }
        if (!quoted && (*p == ' ' || *p == '\t')) break;
        if (i < cap - 1) out[i++] = *p;
        p++;
    }
    out[i] = '\0';
    return p;
}

void __cdecl mainCRTStartup(void) {
    const char *p = GetCommandLineA();
    char tok[MAX_PATH];
    WSADATA wsa;
    ListenArg http_arg, https_arg;
    HANDLE th_http = NULL, th_https = NULL;

    int g_install_certs_only = 0;

    InitializeCriticalSection(&g_log_cs);
    InitializeCriticalSection(&g_db_cs);
    str_copy(g_data_dir, sizeof(g_data_dir), "D:\\gc-server");

    p = next_arg(p, tok, sizeof(tok));
    while (*p) {
        p = next_arg(p, tok, sizeof(tok));
        if (!tok[0]) break;
        if (str_eq_i(tok, "--data-dir")) {
            p = next_arg(p, g_data_dir, sizeof(g_data_dir));
        } else if (str_eq_i(tok, "--http-port")) {
            char v[16]; p = next_arg(p, v, sizeof(v));
            g_http_port = (u16)parse_u32(v);
        } else if (str_eq_i(tok, "--https-port")) {
            char v[16]; p = next_arg(p, v, sizeof(v));
            g_https_port = (u16)parse_u32(v);
        } else if (str_eq_i(tok, "--no-cert-install")) {
            g_install_certs = 0;
        } else if (str_eq_i(tok, "--install-certs-only")) {
            g_install_certs_only = 1;
        }
    }

    CreateDirectoryA(g_data_dir, NULL);
    log_open();
    log_msg("========================================");
    log_msg("gc_server starting (GC 4.74 local NESYS)");
    log_kv_str("data_dir=", g_data_dir);

    if (g_install_certs_only) {
        char root_pfx[MAX_PATH];
        int ok = 0;
        log_msg("mode: --install-certs-only (remote LAN server)");
        configure_nesys_registry();
        build_path(root_pfx, g_data_dir, "certs\\root.pfx");
        g_root_pfx_store = load_pfx_store(root_pfx);
        if (g_root_pfx_store) {
            install_store_certs(g_root_pfx_store, CERT_SYSTEM_STORE_LOCAL_MACHINE, "Root", "LocalMachine\\Root");
            install_store_certs(g_root_pfx_store, CERT_SYSTEM_STORE_LOCAL_MACHINE, "My",   "LocalMachine\\My");
            install_store_certs(g_root_pfx_store, CERT_SYSTEM_STORE_CURRENT_USER,  "My",   "CurrentUser\\My");
            log_msg("root.pfx installed; exiting without starting HTTP/HTTPS listener");
            ok = 1;
        } else {
            log_msg("ERROR: failed to load certs\\root.pfx");
        }
        ExitProcess(ok ? 0 : 1);
    }

    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        log_msg("ERROR: WSAStartup failed");
        ExitProcess(1);
    }

    if (g_install_certs) {
        stop_iis_if_running();
        configure_nesys_registry();
    }

    init_tls();

    http_arg.port = g_http_port;
    http_arg.is_tls = 0;
    th_http = CreateThread(NULL, 0, listener_thread, &http_arg, 0, NULL);

    if (g_tls_ready) {
        https_arg.port = g_https_port;
        https_arg.is_tls = 1;
        th_https = CreateThread(NULL, 0, listener_thread, &https_arg, 0, NULL);
    }

    if (th_http) WaitForSingleObject(th_http, INFINITE);
    else if (th_https) WaitForSingleObject(th_https, INFINITE);
    else Sleep(INFINITE);

    ExitProcess(0);
}
