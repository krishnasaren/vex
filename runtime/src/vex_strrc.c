/* VEX Runtime — language-level `str`: reference-counted, immutable UTF-8.
 *
 * Invariant (relied on by generated code): a `str` with len > 0 has a 16-byte header
 * immediately before its first byte.  String literals carry an "immortal" header, heap
 * strings carry a live reference count.  Zero-length strings need no header.
 */

#include "../include/vex_rt.h"

#include <stdatomic.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    _Atomic uint64_t rc;
    uint64_t         cap;      /* bytes of payload following the header */
} VexStrHdr;

#define VEX_RC_IMMORTAL UINT64_MAX

static inline VexStrHdr* str_hdr(VexStr s)
{
    return (VexStrHdr*)((uintptr_t)s.ptr - sizeof(VexStrHdr));
}

/* Allocates an uninitialised heap string of `len` bytes; the payload is NUL-terminated
 * for C interoperability. `*data` receives the writable payload. */
static VexStr str_alloc(size_t len, char** data)
{
    if (len == 0) {
        *data = NULL;
        return (VexStr){ "", 0 };
    }
    VexStrHdr* h = (VexStrHdr*)vex_alloc(sizeof(VexStrHdr) + len + 1, 8);
    atomic_init(&h->rc, 1);
    h->cap = len + 1;
    char* p = (char*)(h + 1);
    p[len] = '\0';
    *data = p;
    return (VexStr){ p, len };
}

void vex_str_retain(VexStr s)
{
    if (s.len == 0) return;
    VexStrHdr* h = str_hdr(s);
    if (atomic_load_explicit(&h->rc, memory_order_relaxed) == VEX_RC_IMMORTAL) return;
    atomic_fetch_add_explicit(&h->rc, 1, memory_order_relaxed);
}

void vex_str_release(VexStr s)
{
    if (s.len == 0) return;
    VexStrHdr* h = str_hdr(s);
    if (atomic_load_explicit(&h->rc, memory_order_relaxed) == VEX_RC_IMMORTAL) return;
    if (atomic_fetch_sub_explicit(&h->rc, 1, memory_order_acq_rel) == 1)
        vex_free(h, sizeof(VexStrHdr) + h->cap, 8);
}

/* Copies an arbitrary byte view into a fresh heap string. */
VexStr vex_str_own(VexStr view)
{
    char* d;
    VexStr r = str_alloc(view.len, &d);
    if (view.len) memcpy(d, view.ptr, view.len);
    return r;
}

VexStr vex_str_concat2(VexStr a, VexStr b)
{
    char* d;
    VexStr r = str_alloc(a.len + b.len, &d);
    if (a.len) memcpy(d, a.ptr, a.len);
    if (b.len) memcpy(d + a.len, b.ptr, b.len);
    return r;
}

VexStr vex_str_concat_n(const VexStr* parts, size_t n)
{
    size_t total = 0;
    for (size_t i = 0; i < n; ++i) total += parts[i].len;
    char* d;
    VexStr r = str_alloc(total, &d);
    size_t off = 0;
    for (size_t i = 0; i < n; ++i) {
        if (parts[i].len) memcpy(d + off, parts[i].ptr, parts[i].len);
        off += parts[i].len;
    }
    return r;
}

/* ── formatting ({value:spec}) ───────────────────────────────────────────────── */

typedef struct {
    char   fill;
    char   align;      /* '<' '>' '^' or 0 for the type's default */
    char   sign;       /* '+' or 0 */
    bool   alt;        /* '#' */
    bool   zero;
    int    width;
    int    precision;  /* -1 when absent */
    char   type;       /* 0 'd' 'x' 'X' 'o' 'b' 'e' 'f' 'g' 's' 'c' */
} FmtSpec;

static FmtSpec parse_spec(VexStr spec)
{
    FmtSpec f = { ' ', 0, 0, false, false, 0, -1, 0 };
    const char* p = spec.ptr;
    const char* e = spec.ptr + spec.len;
    if (e - p >= 2 && (p[1] == '<' || p[1] == '>' || p[1] == '^')) { f.fill = p[0]; f.align = p[1]; p += 2; }
    else if (p < e && (*p == '<' || *p == '>' || *p == '^')) { f.align = *p++; }
    if (p < e && (*p == '+')) { f.sign = '+'; ++p; }
    if (p < e && *p == '#') { f.alt = true; ++p; }
    if (p < e && *p == '0') { f.zero = true; ++p; }
    while (p < e && *p >= '0' && *p <= '9') f.width = f.width * 10 + (*p++ - '0');
    if (p < e && *p == '.') {
        ++p; f.precision = 0;
        while (p < e && *p >= '0' && *p <= '9') f.precision = f.precision * 10 + (*p++ - '0');
    }
    if (p < e) f.type = *p;
    return f;
}

/* Pads `body` (len bytes) to the spec's width and returns a heap string. */
static VexStr pad(const FmtSpec* f, const char* body, size_t len, char default_align, bool numeric)
{
    size_t width = f->width > 0 ? (size_t)f->width : 0;
    if (width <= len) {
        char* d; VexStr r = str_alloc(len, &d);
        if (len) memcpy(d, body, len);
        return r;
    }
    size_t padn = width - len;
    char align = f->align ? f->align : default_align;
    char* d; VexStr r = str_alloc(width, &d);
    if (f->zero && numeric && !f->align) {
        /* zero padding goes after the sign / prefix */
        size_t sign = (len > 0 && (body[0] == '-' || body[0] == '+')) ? 1 : 0;
        if (len > sign + 1 && body[sign] == '0' && (body[sign+1] == 'x' || body[sign+1] == 'b' || body[sign+1] == 'o')) sign += 2;
        memcpy(d, body, sign);
        memset(d + sign, '0', padn);
        memcpy(d + sign + padn, body + sign, len - sign);
        return r;
    }
    size_t left = align == '<' ? 0 : align == '^' ? padn / 2 : padn;
    size_t right = padn - left;
    memset(d, f->fill, left);
    if (len) memcpy(d + left, body, len);
    memset(d + left + len, f->fill, right);
    return r;
}

static size_t fmt_unsigned(char* buf, uint64_t v, unsigned base, bool upper)
{
    char tmp[72]; size_t n = 0;
    const char* digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    do { tmp[n++] = digits[v % base]; v /= base; } while (v);
    for (size_t i = 0; i < n; ++i) buf[i] = tmp[n - 1 - i];
    return n;
}

static VexStr fmt_integer(bool neg, uint64_t mag, VexStr spec)
{
    FmtSpec f = parse_spec(spec);
    unsigned base = 10; bool upper = false; const char* prefix = "";
    switch (f.type) {
    case 'x': base = 16; prefix = "0x"; break;
    case 'X': base = 16; upper = true; prefix = "0x"; break;
    case 'o': base = 8;  prefix = "0o"; break;
    case 'b': base = 2;  prefix = "0b"; break;
    default: break;
    }
    char buf[96]; size_t n = 0;
    if (neg) buf[n++] = '-'; else if (f.sign == '+') buf[n++] = '+';
    if (f.alt && base != 10) { size_t pl = strlen(prefix); memcpy(buf + n, prefix, pl); n += pl; }
    n += fmt_unsigned(buf + n, mag, base, upper);
    return pad(&f, buf, n, '>', true);
}

VexStr vex_fmt_i64(int64_t v, VexStr spec)
{
    uint64_t mag = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    return fmt_integer(v < 0, mag, spec);
}

VexStr vex_fmt_u64(uint64_t v, VexStr spec) { return fmt_integer(false, v, spec); }

VexStr vex_fmt_f64(double v, VexStr spec)
{
    FmtSpec f = parse_spec(spec);
    char buf[512];
    int n;
    if (isnan(v))      n = snprintf(buf, sizeof buf, "NaN");
    else if (isinf(v)) n = snprintf(buf, sizeof buf, v < 0 ? "-Inf" : (f.sign == '+' ? "+Inf" : "Inf"));
    else if (f.type == 'e')
        n = snprintf(buf, sizeof buf, f.sign == '+' ? "%+.*e" : "%.*e", f.precision >= 0 ? f.precision : 6, v);
    else if (f.precision >= 0 || f.type == 'f')
        n = snprintf(buf, sizeof buf, f.sign == '+' ? "%+.*f" : "%.*f", f.precision >= 0 ? f.precision : 6, v);
    else {
        /* shortest representation that round-trips */
        int prec = 1;
        for (; prec <= 17; ++prec) {
            snprintf(buf, sizeof buf, "%.*g", prec, v);
            if (strtod(buf, NULL) == v) break;
        }
        n = snprintf(buf, sizeof buf, f.sign == '+' ? "%+.*g" : "%.*g", prec > 17 ? 17 : prec, v);
        /* whole numbers print as 3.0, not 3 */
        if (!strpbrk(buf, ".eEn")) { buf[n++] = '.'; buf[n++] = '0'; buf[n] = '\0'; }
    }
    if (n < 0) n = 0;
    return pad(&f, buf, (size_t)n, '>', true);
}

VexStr vex_fmt_bool(bool v, VexStr spec)
{
    FmtSpec f = parse_spec(spec);
    return pad(&f, v ? "true" : "false", v ? 4 : 5, '<', false);
}

VexStr vex_fmt_char(uint32_t cp, VexStr spec)
{
    FmtSpec f = parse_spec(spec);
    char b[4]; size_t n;
    if (cp < 0x80)       { b[0] = (char)cp; n = 1; }
    else if (cp < 0x800) { b[0] = (char)(0xC0 | (cp >> 6)); b[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000) {
        char t[3] = { (char)(0xE0 | (cp >> 12)), (char)(0x80 | ((cp >> 6) & 0x3F)), (char)(0x80 | (cp & 0x3F)) };
        memcpy(b, t, 3); n = 3;
    } else {
        char t[4] = { (char)(0xF0 | (cp >> 18)), (char)(0x80 | ((cp >> 12) & 0x3F)),
                      (char)(0x80 | ((cp >> 6) & 0x3F)), (char)(0x80 | (cp & 0x3F)) };
        memcpy(b, t, 4); n = 4;
    }
    return pad(&f, b, n, '<', false);
}

VexStr vex_fmt_str(VexStr s, VexStr spec)
{
    FmtSpec f = parse_spec(spec);
    size_t len = s.len;
    if (f.precision >= 0 && (size_t)f.precision < len) len = (size_t)f.precision;
    return pad(&f, s.ptr, len, '<', false);
}
