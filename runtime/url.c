// Tandem runtime: the `url` namespace.
//
// Splitting and joining a URI reference, and percent-encoding. This is RFC 3986
// as programs actually use it: the five components, the authority split into
// userinfo, host and port, and the two encoders (one that keeps the reserved
// characters, one that does not).
//
// A relative reference is legal input: "/a/b?x=1" splits into an empty scheme
// and host with path "/a/b", which is what a Location header looks like.

#include "tandem.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static char *dup_range(const char *s, size_t n) {
    char *out = (char *)malloc(n + 1);
    if (!out) abort();
    memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

void tandem_url_parts_clear(UrlParts *u) {
    free(u->scheme);
    free(u->userinfo);
    free(u->host);
    free(u->port);
    free(u->path);
    free(u->query);
    free(u->fragment);
    memset(u, 0, sizeof *u);
}

// Splits a URI reference. Returns false only for input that cannot be a
// reference at all: a ']' without its '[' in the authority, or a port that is
// not a number.
bool tandem_url_split(const char *s, UrlParts *u) {
    memset(u, 0, sizeof *u);
    u->scheme = strdup("");
    u->userinfo = strdup("");
    u->host = strdup("");
    u->port = strdup("");
    u->path = strdup("");
    u->query = strdup("");
    u->fragment = strdup("");
    if (!u->scheme || !u->userinfo || !u->host || !u->port || !u->path ||
        !u->query || !u->fragment)
        abort();

    const char *p = s;
    // scheme: ALPHA *( ALPHA / DIGIT / "+" / "-" / "." ) ":" and it has to come
    // before any '/', '?' or '#' to be a scheme rather than part of a path.
    const char *colon = strchr(p, ':');
    const char *first_delim = p + strcspn(p, "/?#");
    if (colon && colon < first_delim) {
        bool ok = isalpha((unsigned char)p[0]) != 0;
        for (const char *q = p; ok && q < colon; q++) {
            unsigned char c = (unsigned char)*q;
            if (!isalnum(c) && c != '+' && c != '-' && c != '.') ok = false;
        }
        if (ok) {
            free(u->scheme);
            u->scheme = dup_range(p, (size_t)(colon - p));
            p = colon + 1;
        }
    }

    if (p[0] == '/' && p[1] == '/') {
        u->slashes = true;
        p += 2;
        const char *authority_end = p + strcspn(p, "/?#");
        const char *at = NULL;
        for (const char *q = p; q < authority_end; q++) {
            if (*q == '@') at = q;
        }
        if (at) {
            free(u->userinfo);
            u->userinfo = dup_range(p, (size_t)(at - p));
            p = at + 1;
        }
        const char *host_start = p, *host_end;
        if (p < authority_end && *p == '[') {
            const char *close = memchr(p, ']', (size_t)(authority_end - p));
            if (!close) return false;
            free(u->host);
            u->host = dup_range(p, (size_t)(close - p + 1));
            host_start = close + 1;
            host_end = authority_end;
            p = close + 1;
        } else {
            const char *c = memchr(p, ':', (size_t)(authority_end - p));
            host_end = c ? c : authority_end;
            free(u->host);
            u->host = dup_range(host_start, (size_t)(host_end - host_start));
            p = host_end;
        }
        if (p < authority_end && *p == ':') {
            const char *port_start = ++p;
            while (p < authority_end && isdigit((unsigned char)*p)) p++;
            if (p != authority_end) return false;
            free(u->port);
            u->port = dup_range(port_start, (size_t)(p - port_start));
        } else if (p != authority_end) {
            return false;
        }
    }

    const char *frag = strchr(p, '#');
    const char *before_frag = frag ? frag : p + strlen(p);
    const char *qmark = memchr(p, '?', (size_t)(before_frag - p));
    const char *path_end = qmark ? qmark : before_frag;
    free(u->path);
    u->path = dup_range(p, (size_t)(path_end - p));
    if (qmark) {
        free(u->query);
        u->query = dup_range(qmark + 1, (size_t)(before_frag - qmark - 1));
    }
    if (frag) {
        free(u->fragment);
        u->fragment = dup_range(frag + 1, strlen(frag + 1));
    }
    return true;
}

// Rebuilds the reference from its parts. An empty component contributes
// nothing, so a parsed-then-formatted URL is stable.
char *tandem_url_join(const UrlParts *u) {
    size_t total = strlen(u->scheme) + strlen(u->userinfo) + strlen(u->host) +
                   strlen(u->port) + strlen(u->path) + strlen(u->query) +
                   strlen(u->fragment) + 16;
    char *out = (char *)malloc(total);
    if (!out) abort();
    size_t at = 0;
    if (u->scheme[0]) at += (size_t)snprintf(out + at, total - at, "%s:", u->scheme);
    if (u->slashes || u->host[0] || u->userinfo[0] || u->port[0]) {
        at += (size_t)snprintf(out + at, total - at, "//");
        if (u->userinfo[0]) at += (size_t)snprintf(out + at, total - at, "%s@", u->userinfo);
        at += (size_t)snprintf(out + at, total - at, "%s", u->host);
        if (u->port[0]) at += (size_t)snprintf(out + at, total - at, ":%s", u->port);
    }
    at += (size_t)snprintf(out + at, total - at, "%s", u->path);
    if (u->query[0]) at += (size_t)snprintf(out + at, total - at, "?%s", u->query);
    if (u->fragment[0]) at += (size_t)snprintf(out + at, total - at, "#%s", u->fragment);
    out[at] = '\0';
    return out;
}

static bool is_unreserved(unsigned char c) {
    return isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~';
}

// The reserved characters of RFC 3986 section 2.2. `keep_reserved` is the
// difference between encodeURI (keeps them, so the URL still means what it
// meant) and encodeURIComponent (encodes them, so a value can sit inside one).
static bool is_reserved(unsigned char c) {
    return strchr(":/?#[]@!$&'()*+,;=", c) != NULL;
}

char *tandem_url_encode(const char *s, bool keep_reserved) {
    size_t n = strlen(s);
    char *out = (char *)malloc(n * 3 + 1);
    if (!out) abort();
    static const char hex[] = "0123456789ABCDEF";
    size_t at = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (is_unreserved(c) || (keep_reserved && is_reserved(c))) {
            out[at++] = (char)c;
        } else {
            out[at++] = '%';
            out[at++] = hex[c >> 4];
            out[at++] = hex[c & 15];
        }
    }
    out[at] = '\0';
    return out;
}

// Decodes %XX. A '%' that is not followed by two hex digits is kept as it is
// rather than treated as an error, which is what every URL parser in practice
// does and is the difference between a program that copes and one that throws
// on a stray '%' in a query string.
char *tandem_url_decode(const char *s) {
    size_t n = strlen(s);
    char *out = (char *)malloc(n + 1);
    if (!out) abort();
    size_t at = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%' && i + 2 < n && isxdigit((unsigned char)s[i + 1]) &&
            isxdigit((unsigned char)s[i + 2])) {
            char hex[3] = {s[i + 1], s[i + 2], 0};
            out[at++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else {
            out[at++] = s[i];
        }
    }
    out[at] = '\0';
    return out;
}

// ---- the Value-level surface -------------------------------------------

static char *field_dup(Value obj, const char *key, const char *fallback) {
    if (!tandem_objmap_has(obj, key)) return strdup(fallback);
    Value v = tandem_objmap_get(obj, key, 0, 0);
    if (!is_str(v)) return strdup(fallback);
    return strdup(str_view(v)->data);
}

// url.parse(text): the components as an object. The two separators that are
// part of the component in the serialised form (":" after the scheme, "?" and
// "#" before the query and fragment) are kept in the fields, because a program
// that reassembles a URL from them expects to paste them back.
Value tandem_url_parse_value(const char *s) {
    UrlParts u;
    if (!tandem_url_split(s, &u))
        tandem_panic("Type error: url.parse got a malformed URL", 0, 0);
    Value o = tandem_objmap_new();
    char *href = tandem_url_join(&u);
    tandem_objmap_set(o, "href", tandem_str_new(href, strlen(href)));
    free(href);
    // A relative reference has no scheme, and ":" is not an empty scheme.
    size_t pn = strlen(u.scheme) + 2;
    char *proto = (char *)malloc(pn);
    if (!proto) abort();
    if (u.scheme[0]) snprintf(proto, pn, "%s:", u.scheme); else proto[0] = 0;
    tandem_objmap_set(o, "protocol", tandem_str_new(proto, strlen(proto)));
    free(proto);
    tandem_objmap_set(o, "host", tandem_str_new(u.host, strlen(u.host)));
    tandem_objmap_set(o, "hostname", tandem_str_new(u.host, strlen(u.host)));
    tandem_objmap_set(o, "port", tandem_str_new(u.port, strlen(u.port)));
    tandem_objmap_set(o, "pathname", tandem_str_new(u.path, strlen(u.path)));
    size_t qn = strlen(u.query) + 2;
    char *search = (char *)malloc(qn);
    if (!search) abort();
    if (u.query[0]) snprintf(search, qn, "?%s", u.query); else search[0] = 0;
    tandem_objmap_set(o, "search", tandem_str_new(search, strlen(search)));
    free(search);
    size_t fn = strlen(u.fragment) + 2;
    char *hash = (char *)malloc(fn);
    if (!hash) abort();
    if (u.fragment[0]) snprintf(hash, fn, "#%s", u.fragment); else hash[0] = 0;
    tandem_objmap_set(o, "hash", tandem_str_new(hash, strlen(hash)));
    free(hash);
    tandem_objmap_set(o, "userinfo", tandem_str_new(u.userinfo, strlen(u.userinfo)));
    // The reference's own field: true when the reference string carried the
    // '//' authority marker, null when it did not. It exists so that format can
    // rebuild the same string, and without it `file:///x` comes back as
    // `file:/x`.
    tandem_objmap_set(o, "slashes", u.slashes ? V_TRUE : V_NULL);
    tandem_url_parts_clear(&u);
    return o;
}

// url.format(object): the inverse, accepting the fields url.parse produces and
// tolerating a protocol written with or without its ':' and a search written
// with or without its '?'.
char *tandem_url_format_value(Value obj) {
    UrlParts u;
    u.scheme = field_dup(obj, "protocol", "");
    u.userinfo = field_dup(obj, "userinfo", "");
    u.host = field_dup(obj, "host", "");
    u.port = field_dup(obj, "port", "");
    u.path = field_dup(obj, "pathname", "");
    u.query = field_dup(obj, "search", "");
    u.fragment = field_dup(obj, "hash", "");
    if (!u.scheme || !u.userinfo || !u.host || !u.port || !u.path || !u.query ||
        !u.fragment)
        abort();
    // A `slashes` field decides the authority marker; without one, a non-empty
    // authority component says the reference had one, which is how every URL
    // this tree answers before now was written.
    u.slashes = false;
    if (tandem_objmap_has(obj, "slashes")) {
        Value slashes = tandem_objmap_get(obj, "slashes", 0, 0);
        u.slashes = slashes == V_TRUE || (is_num(slashes) && to_double(slashes) != 0.0);
    }
    size_t n = strlen(u.scheme);
    if (n && u.scheme[n - 1] == ':') u.scheme[n - 1] = 0;
    if (u.query[0] == '?') memmove(u.query, u.query + 1, strlen(u.query));
    if (u.fragment[0] == '#') memmove(u.fragment, u.fragment + 1, strlen(u.fragment));
    char *out = tandem_url_join(&u);
    tandem_url_parts_clear(&u);
    return out;
}

// ---- the ECMAScript URI functions ---------------------------------------
//
// `encodeURIComponent` and `encodeURI` are not the escape above. ECMAScript
// leaves the marks `- _ . ! ~ * ' ( )` bare, which the URL-internal encoder
// escapes, and `encodeURI` alone keeps the characters that give a URI its
// structure -- so the two sets are written out here rather than shared. A
// program compares these against node, not against RFC 3986 alone, and a
// caller cannot tell a subtly different set from a correct one.
static bool uri_keeps(unsigned char c, bool component) {
    // ASCII spelled out rather than `isalnum`: that one answers from the
    // locale, and under an 8-bit LC_CTYPE it calls a byte of a UTF-8 character
    // a letter and leaves it unescaped.
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
        return true;
    if (strchr("-_.!~*'()", c) != NULL) return true;
    // `[` and `]` are escaped by both, which is what ECMAScript does even
    // though RFC 3986 counts them as reserved.
    return !component && strchr(";/?:@&=+$,#", c) != NULL;
}

char *tandem_uri_encode(const char *s, bool component) {
    size_t n = strlen(s);
    char *out = (char *)malloc(n * 3 + 1);
    if (!out) abort();
    static const char hex[] = "0123456789ABCDEF";
    size_t at = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (uri_keeps(c, component)) {
            out[at++] = (char)c;
            continue;
        }
        out[at++] = '%';
        out[at++] = hex[c >> 4];
        out[at++] = hex[c & 15];
    }
    out[at] = '\0';
    return out;
}

static bool uri_is_hex(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// The octet an escape stands for, or -1 when this is not a `%XX` with two hex
// digits. `len` receives the escape's width so the caller can step over it.
static int uri_escaped_octet(const char *s, size_t n, size_t i, size_t *len) {
    if (s[i] != '%' || i + 2 >= n) return -1;
    unsigned char h = (unsigned char)s[i + 1];
    unsigned char l = (unsigned char)s[i + 2];
    if (!uri_is_hex(h) || !uri_is_hex(l)) return -1;
    char text[3] = {s[i + 1], s[i + 2], 0};
    *len = 3;
    return (int)strtol(text, NULL, 16);
}

// How many octets the lead of a multi-byte sequence claims, or 0 when it
// cannot start one: the bounds reject overlong forms, surrogates and anything
// past U+10FFFF, which is what ECMAScript's decoders report as malformed.
static int uri_utf8_lead(unsigned char c, unsigned char *lo, unsigned char *hi) {
    *lo = 0x80;
    *hi = 0xBF;
    if (c < 0x80) return 1;
    if (c >= 0xC2 && c <= 0xDF) return 2;
    if (c == 0xE0) {
        *lo = 0xA0;
        return 3;
    }
    if (c >= 0xE1 && c <= 0xEC) return 3;
    if (c == 0xED) {
        *hi = 0x9F;
        return 3;
    }
    if (c >= 0xEE && c <= 0xEF) return 3;
    if (c == 0xF0) {
        *lo = 0x90;
        return 4;
    }
    if (c >= 0xF1 && c <= 0xF3) return 4;
    if (c == 0xF4) {
        *hi = 0x8F;
        return 4;
    }
    return 0;
}

static void uri_malformed(void) {
    tandem_throw(tandem_error_new("URIError: URI malformed"));
}

// Decodes a run of escapes. `component` is decodeURIComponent, which decodes
// every escape; decodeURI keeps the escapes of the characters that give a URI
// its structure, exactly as they were written, so the URI still means what it
// meant. A malformed escape, or escaped bytes that are not one UTF-8 sequence,
// throws URIError and returns NULL: the caller has to return at once.
//
// `len` receives the decoded length, because `%00` is a legal escape and the
// text it decodes to has a NUL in the middle.
char *tandem_uri_decode(const char *s, bool component, size_t *len) {
    size_t n = strlen(s);
    char *out = (char *)malloc(n + 1);
    if (!out) abort();
    size_t at = 0;
    size_t i = 0;
    while (i < n) {
        if (s[i] != '%') {
            out[at++] = s[i++];
            continue;
        }
        size_t start = i;
        size_t len = 0;
        int lead = uri_escaped_octet(s, n, i, &len);
        if (lead < 0) {
            free(out);
            uri_malformed();
            return NULL;
        }
        unsigned char lo, hi;
        int count = uri_utf8_lead((unsigned char)lead, &lo, &hi);
        if (count == 0) {
            free(out);
            uri_malformed();
            return NULL;
        }
        unsigned char bytes[4];
        bytes[0] = (unsigned char)lead;
        i += len;
        for (int k = 1; k < count; k++) {
            size_t clen = 0;
            int c = uri_escaped_octet(s, n, i, &clen);
            if (c < 0 || (unsigned char)c < lo || (unsigned char)c > hi) {
                free(out);
                uri_malformed();
                return NULL;
            }
            bytes[k] = (unsigned char)c;
            i += clen;
            lo = 0x80;
            hi = 0xBF;
        }
        if (!component && count == 1 && strchr(";/?:@&=+$,#", lead) != NULL) {
            // decodeURI leaves the separators escaped, with their own hex
            // digits, so `%2C` stays `%2C` and `%3f` stays `%3f`.
            memcpy(out + at, s + start, i - start);
            at += i - start;
            continue;
        }
        memcpy(out + at, bytes, (size_t)count);
        at += (size_t)count;
    }
    out[at] = '\0';
    *len = at;
    return out;
}

// The path portion of a file URL. A filesystem path and a URL path are not the
// same string: '%', '?' and '#' in a file name would change what the URL means,
// and a space or a non-ASCII byte is not legal there unescaped. What stays
// literal is the unreserved set, the sub-delimiters, ':' and '@' (which a POSIX
// file name may contain) and the '/' separator; every other byte becomes a
// UTF-8 percent escape in upper case, which is what the reference produces.
char *tandem_file_path_escape(const char *path) {
    size_t n = strlen(path);
    char *out = (char *)malloc(n * 3 + 1);
    if (!out) abort();
    static const char hex[] = "0123456789ABCDEF";
    size_t at = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)path[i];
        bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || (c != 0 && strchr("-._~!$&'()*+,;=:@/", c) != NULL);
        if (keep) {
            out[at++] = (char)c;
        } else {
            out[at++] = '%';
            out[at++] = hex[c >> 4];
            out[at++] = hex[c & 0x0f];
        }
    }
    out[at] = '\0';
    return out;
}
