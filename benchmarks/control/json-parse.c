#define _GNU_SOURCE 1
/* JSON parse: a document of n objects, each {"id":i,"name":"n<i>","v":<f>}, into
 * a DOM, then a checksum over it.
 *
 *   json-parse [n]        default 20000
 *
 * The C side is the JSON parser a C programmer writes for this job: a recursive
 * descent reader over the text with a bump arena for the nodes, which is what
 * makes it fast. It is not a library call, because C has no JSON in its
 * standard library and the comparison would otherwise be against nothing. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "bench-timer.h"

enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ };

typedef struct JVal JVal;
typedef struct { const char *k; size_t klen; JVal *v; } JPair;

struct JVal {
    int t;
    double num;
    const char *s;
    size_t slen;
    JPair *pairs;
    size_t npair;
    JVal **items;
    size_t nitems;
};

static char *arena;
static size_t arena_at, arena_cap;
static void *arena_alloc(size_t n) {
    n = (n + 15u) & ~(size_t)15u;
    if (arena_at + n > arena_cap) return NULL;
    void *p = arena + arena_at;
    arena_at += n;
    return p;
}

static JVal *parse_value(const char **p);

static void skip_ws(const char **p) {
    while (**p == ' ' || **p == '\n' || **p == '\t' || **p == '\r') (*p)++;
}

static JVal *new_val(int t) {
    JVal *v = arena_alloc(sizeof *v);
    if (!v) return NULL;
    memset(v, 0, sizeof *v);
    v->t = t;
    return v;
}

static JVal *parse_string(const char **p) {
    /* the workload's text has no escapes; a general reader would handle them */
    const char *start = ++(*p);
    while (**p && **p != '"') (*p)++;
    JVal *v = new_val(J_STR);
    if (!v) return NULL;
    v->s = start;
    v->slen = (size_t)(*p - start);
    if (**p == '"') (*p)++;
    return v;
}

static JVal *parse_number(const char **p) {
    char *end;
    double d = strtod(*p, &end);
    *p = end;
    JVal *v = new_val(J_NUM);
    if (!v) return NULL;
    v->num = d;
    return v;
}

static JVal *parse_array(const char **p) {
    (*p)++;
    JVal *v = new_val(J_ARR);
    if (!v) return NULL;
    size_t cap = 8;
    v->items = arena_alloc(cap * sizeof(JVal *));
    if (!v->items) return NULL;
    skip_ws(p);
    if (**p == ']') { (*p)++; return v; }
    for (;;) {
        if (v->nitems == cap) {
            size_t ncap = cap * 2;
            JVal **grown = arena_alloc(ncap * sizeof(JVal *));
            if (!grown) return NULL;
            memcpy(grown, v->items, v->nitems * sizeof(JVal *));
            v->items = grown;
            cap = ncap;
        }
        JVal *item = parse_value(p);
        if (!item) return NULL;
        v->items[v->nitems++] = item;
        skip_ws(p);
        if (**p == ',') { (*p)++; continue; }
        if (**p == ']') { (*p)++; break; }
        return NULL;
    }
    return v;
}

static JVal *parse_object(const char **p) {
    (*p)++;
    JVal *v = new_val(J_OBJ);
    if (!v) return NULL;
    size_t cap = 4;
    v->pairs = arena_alloc(cap * sizeof(JPair));
    if (!v->pairs) return NULL;
    skip_ws(p);
    if (**p == '}') { (*p)++; return v; }
    for (;;) {
        skip_ws(p);
        if (**p != '"') return NULL;
        const char *kstart = ++(*p);
        while (**p && **p != '"') (*p)++;
        const char *kend = *p;
        if (**p == '"') (*p)++;
        skip_ws(p);
        if (**p != ':') return NULL;
        (*p)++;
        if (v->npair == cap) {
            size_t ncap = cap * 2;
            JPair *grown = arena_alloc(ncap * sizeof(JPair));
            if (!grown) return NULL;
            memcpy(grown, v->pairs, v->npair * sizeof(JPair));
            v->pairs = grown;
            cap = ncap;
        }
        v->pairs[v->npair].k = kstart;
        v->pairs[v->npair].klen = (size_t)(kend - kstart);
        v->pairs[v->npair].v = parse_value(p);
        if (!v->pairs[v->npair].v) return NULL;
        v->npair++;
        skip_ws(p);
        if (**p == ',') { (*p)++; continue; }
        if (**p == '}') { (*p)++; break; }
        return NULL;
    }
    return v;
}

static JVal *parse_value(const char **p) {
    skip_ws(p);
    switch (**p) {
    case '{': return parse_object(p);
    case '[': return parse_array(p);
    case '"': return parse_string(p);
    case 't': *p += 4; { JVal *v = new_val(J_BOOL); if (v) v->num = 1; return v; }
    case 'f': *p += 5; return new_val(J_BOOL);
    case 'n': *p += 4; return new_val(J_NULL);
    default: return parse_number(p);
    }
}

int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 20000L;

    size_t cap = (size_t)n * 64 + 4096;
    char *text = malloc(cap);
    if (!text) return 2;
    size_t len = 0;
    uint32_t s = 12345;
    len += (size_t)snprintf(text + len, cap - len, "{\"items\":[");
    for (long i = 0; i < n; i++) {
        unsigned r = bench_rand(&s) % 1000u;
        len += (size_t)snprintf(text + len, cap - len,
                                "%s{\"id\":%ld,\"name\":\"n%ld\",\"v\":%u.%u}",
                                i ? "," : "", i, i, r / 10u, r % 10u);
    }
    len += (size_t)snprintf(text + len, cap - len, "]}");

    size_t arena_size = (size_t)n * 512 + (1u << 20);
    arena_cap = arena_size;
    arena = malloc(arena_cap);
    if (!arena) return 2;

    int64_t t0 = bench_now_ns();
    const char *p = text;
    arena_at = 0;
    JVal *root = parse_value(&p);
    if (!root || root->t != J_OBJ) { printf("parse failed\n"); return 3; }
    JVal *items = NULL;
    for (size_t i = 0; i < root->npair; i++) {
        if (root->pairs[i].klen == 5 && memcmp(root->pairs[i].k, "items", 5) == 0)
            items = root->pairs[i].v;
    }
    if (!items) { printf("no items\n"); return 3; }
    double sum = 0;
    long namelen = 0;
    for (size_t i = 0; i < items->nitems; i++) {
        JVal *o = items->items[i];
        for (size_t j = 0; j < o->npair; j++) {
            const JPair *kv = &o->pairs[j];
            if (kv->klen == 2 && kv->k[0] == 'i' && kv->k[1] == 'd') sum += kv->v->num;
            else if (kv->klen == 4 && memcmp(kv->k, "name", 4) == 0) namelen += (long)kv->v->slen;
            else if (kv->klen == 1 && kv->k[0] == 'v') sum += kv->v->num;
        }
    }

    char line[160];
    snprintf(line, sizeof line, "json-parse objects=%ld bytes=%zu sum=%ld namelen=%ld",
             items->nitems, len, (long)(sum + 0.5), namelen);
    bench_report(line, t0);
    free(text);
    free(arena);
    return 0;
}
