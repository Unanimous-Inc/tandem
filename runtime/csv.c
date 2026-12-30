// CSV (RFC 4180), read into rows and written back out.
//
// A file is records separated by a newline, each a list of fields separated by
// a comma. A field that holds a comma, a double quote or a newline is wrapped
// in double quotes, and a quote inside such a field is written twice. The
// reader accepts CRLF or LF, drops a final empty line, and answers a record
// per line; the writer quotes only the fields that need it.
//
// Reading can return the records as arrays of strings or, with a header, as
// objects keyed by the first record; writing takes either shape and writes the
// header row for objects.

#include "tandem.h"

Value tdm_export_rt_csv_csv_stringify(Value, int, Value, Value, Value, Value, Value, Value);
Value tdm_export_rt_csv_csv_parse(Value, int, Value, Value, Value, Value, Value, Value);
int64_t tdm_rt_csv_load(void);

#include <stdlib.h>
#include <string.h>

typedef struct {
    char *data;
    size_t len, cap;
    bool ok;
} CsvOut;

static void csv_put(CsvOut *o, const char *p, size_t n) {
    if (!o->ok) return;
    if (o->len + n > o->cap) {
        size_t cap = o->cap ? o->cap : 256;
        while (cap < o->len + n) cap *= 2;
        char *d = (char *)realloc(o->data, cap);
        if (!d) {
            o->ok = false;
            return;
        }
        o->data = d;
        o->cap = cap;
    }
    if (n) memcpy(o->data + o->len, p, n);
    o->len += n;
}

static void csv_putc(CsvOut *o, char c) { csv_put(o, &c, 1); }

static bool csv_is_bool(Value v) { return v == V_TRUE || v == V_FALSE; }

// The keys of an object in insertion order, as an array of C strings pointing
// into the object's own key storage.
static uint32_t csv_keys(Value obj, char ***out) {
    ObjMap *m = (ObjMap *)to_ptr(obj);
    uint32_t *order = m->len ? (uint32_t *)malloc((size_t)m->len * sizeof(uint32_t)) : NULL;
    uint32_t n = order ? tandem_objmap_order(m, order) : 0;
    char **keys = (char **)malloc((m->len ? m->len : 1) * sizeof(char *));
    for (uint32_t i = 0; i < m->len; i++) keys[i] = m->keys[order && i < n ? order[i] : i];
    free(order);
    *out = keys;
    return m->len;
}

// csv.stringify(rows, header?) -> text. `rows` is an array of arrays or of
// objects; for objects the header row is the first object's keys unless the
// second argument is false.
static void csv_field_out(CsvOut *out, const char *text, size_t tlen) {
    bool quote = false;
    for (size_t c = 0; c < tlen; c++)
        if (text[c] == ',' || text[c] == '"' || text[c] == '\n' || text[c] == '\n') quote = true;
    if (quote) csv_putc(out, '"');
    for (size_t c = 0; c < tlen; c++) {
        if (text[c] == '"') csv_putc(out, '"');
        csv_putc(out, text[c]);
    }
    if (quote) csv_putc(out, '"');
}

static void csv_value_out(CsvOut *out, Value f) {
    if (is_str(f)) {
        Str *s = str_view(f);
        csv_field_out(out, s->data, s->len);
    } else if (is_num(f)) {
        char num[64];
        int n = snprintf(num, sizeof num, "%g", to_double(f));
        csv_field_out(out, num, (size_t)n);
    } else if (f == V_TRUE) {
        csv_field_out(out, "true", 4);
    } else if (f == V_FALSE) {
        csv_field_out(out, "false", 5);
    }
}

static Value csv_stringify_c(Value rows, Value a1) {
    if (!is_arr(rows)) {
        tandem_throw(tandem_error_new("Type error: csv.stringify expects an array of rows"));
        return V_UNDEF;
    }
    Arr *list = as_arr(rows);
    bool want_header = true;
    if (csv_is_bool(a1)) want_header = a1 == V_TRUE;

    CsvOut out = {NULL, 0, 0, true};
    char **keys = NULL;
    uint32_t nkeys = 0;
    Value first = list->len ? list->data[0] : V_UNDEF;
    bool objects = is_objmap(first);
    if (objects) nkeys = csv_keys(first, &keys);
    if (objects && want_header) {
        for (uint32_t i = 0; i < nkeys; i++) {
            if (i) csv_putc(&out, ',');
            csv_field_out(&out, keys[i], strlen(keys[i]));
        }
        csv_putc(&out, '\n');
    }
    for (uint32_t r = 0; r < list->len; r++) {
        Value row = list->data[r];
        if (objects) {
            if (!is_objmap(row)) {
                free(keys);
                free(out.data);
                tandem_throw(tandem_error_new("Type error: csv.stringify: every row is an array or an object"));
                return V_UNDEF;
            }
            for (uint32_t i = 0; i < nkeys; i++) {
                if (i) csv_putc(&out, ',');
                Value f = tandem_member_get_optional(row, keys[i], 0, 0);
                csv_value_out(&out, f);
            }
            csv_putc(&out, '\n');
        } else if (is_arr(row)) {
            Arr *fields = as_arr(row);
            for (uint32_t i = 0; i < fields->len; i++) {
                if (i) csv_putc(&out, ',');
                csv_value_out(&out, fields->data[i]);
            }
            csv_putc(&out, '\n');
        } else {
            free(keys);
            free(out.data);
            tandem_throw(tandem_error_new("Type error: csv.stringify: every row is an array or an object"));
            return V_UNDEF;
        }
    }
    free(keys);
    if (!out.ok) {
        free(out.data);
        tandem_throw(tandem_error_new("csv: out of memory writing"));
        return V_UNDEF;
    }
    Value r = tandem_str_new(out.data ? out.data : "", out.len);
    free(out.data);
    return r;
}

// csv.parse(text, header?) -> the records. With header true (or an array of
// header names) each record is an object.
static Value csv_parse_c(Value v, Value a1) {
    if (!is_str(v)) {
        tandem_throw(tandem_error_new("Type error: csv.parse expects a string"));
        return V_UNDEF;
    }
    Str *s = str_view(v);
    const char *p = s->data;
    size_t n = s->len, i = 0;

    // Records of fields, each field a malloc'd string.
    typedef struct {
        char **fields;
        size_t count;
    } Rec;
    Rec *recs = NULL;
    size_t nrecs = 0, cap_recs = 0;

    CsvOut field = {NULL, 0, 0, true};
    while (i <= n) {
        if (i == n && field.len == 0 && nrecs > 0) break;
        // One field.
        field.len = 0;
        if (i < n && p[i] == '"') {
            i++;
            while (i < n) {
                if (p[i] == '"') {
                    if (i + 1 < n && p[i + 1] == '"') {
                        csv_putc(&field, '"');
                        i += 2;
                        continue;
                    }
                    i++;
                    break;
                }
                csv_putc(&field, p[i++]);
            }
            // Anything up to the next comma or newline is part of the field.
            while (i < n && p[i] != ',' && p[i] != '\n' && p[i] != '\r') csv_putc(&field, p[i++]);
        } else {
            while (i < n && p[i] != ',' && p[i] != '\n' && p[i] != '\r') csv_putc(&field, p[i++]);
        }
        if (!nrecs) {
            nrecs = 1;
            cap_recs = 8;
            recs = (Rec *)calloc(cap_recs, sizeof(Rec));
            if (!recs) goto oom;
        }
        Rec *cur = &recs[nrecs - 1];
        cur->fields = (char **)realloc(cur->fields, (cur->count + 1) * sizeof(char *));
        if (!cur->fields) goto oom;
        cur->fields[cur->count] = (char *)malloc(field.len + 1);
        if (!cur->fields[cur->count]) goto oom;
        memcpy(cur->fields[cur->count], field.data ? field.data : "", field.len);
        cur->fields[cur->count][field.len] = 0;
        cur->count++;
        if (i < n && p[i] == ',') {
            i++;
            continue;
        }
        if (i < n && p[i] == '\r') i++;
        if (i < n && p[i] == '\n') i++;
        // End of record; skip a final newline at the end of the text.
        if (i >= n) break;
        if (nrecs == cap_recs) {
            cap_recs *= 2;
            recs = (Rec *)realloc(recs, cap_recs * sizeof(Rec));
            if (!recs) goto oom;
            memset(recs + nrecs, 0, sizeof(Rec));
        }
        // A trailing empty line (newline at the end) is not a record.
        nrecs++;
    }
    // Drop a record that is one empty field at the very end (a trailing newline).
    if (nrecs > 0 && recs[nrecs - 1].count == 1 && recs[nrecs - 1].fields[0][0] == 0) {
        free(recs[nrecs - 1].fields[0]);
        free(recs[nrecs - 1].fields);
        nrecs--;
    }

    Value out = tandem_array_new(nrecs);
    bool header = a1 == V_TRUE;
    Arr *names = NULL;
    if (is_arr(a1)) {
        names = as_arr(a1);
        header = true;
    }
    size_t start = 0;
    size_t header_count = 0;
    if (header) {
        if (names) {
            header_count = names->len;
        } else if (nrecs > 0) {
            header_count = recs[0].count;
        }
        start = nrecs > 0 ? 1 : 0;
    }
    for (size_t r = start; r < nrecs; r++) {
        if (!header) {
            Value row = tandem_array_new(recs[r].count);
            for (size_t c = 0; c < recs[r].count; c++)
                tandem_array_push(row, tandem_str_new(recs[r].fields[c], strlen(recs[r].fields[c])));
            tandem_array_push(out, row);
        } else {
            Value obj = tandem_objmap_new();
            for (size_t c = 0; c < header_count; c++) {
                const char *key;
                if (names) {
                    Value k = names->data[c];
                    key = is_str(k) ? str_view(k)->data : "";
                } else {
                    key = recs[0].fields[c];
                }
                const char *val = c < recs[r].count ? recs[r].fields[c] : "";
                tandem_objmap_set(obj, key, tandem_str_new(val, strlen(val)));
            }
            tandem_array_push(out, obj);
        }
    }
    for (size_t r = 0; r < nrecs; r++) {
        for (size_t c = 0; c < recs[r].count; c++) free(recs[r].fields[c]);
        free(recs[r].fields);
    }
    free(recs);
    free(field.data);
    return out;
oom:
    free(field.data);
    free(recs);
    tandem_throw(tandem_error_new("csv: out of memory parsing"));
    return V_UNDEF;
}

static Value csv_stringify(Value rows, Value a1) {
    if (tandem_tdm_c_twin()) return csv_stringify_c(rows, a1);
    tdm_rt_csv_load();
    tandem_tdm_log("csv stringify");
    return tdm_export_rt_csv_csv_stringify(V_UNDEF, 2, rows, a1, V_UNDEF, V_UNDEF,
                                           V_UNDEF, V_UNDEF);
}

static Value csv_parse(Value v, Value a1) {
    if (tandem_tdm_c_twin()) return csv_parse_c(v, a1);
    tdm_rt_csv_load();
    tandem_tdm_log("csv parse");
    return tdm_export_rt_csv_csv_parse(V_UNDEF, 2, v, a1, V_UNDEF, V_UNDEF, V_UNDEF,
                                       V_UNDEF);
}

Value tandem_csv_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)argc;
    (void)a2;
    switch (id) {
    case M_CSV_PARSE:
        return csv_parse(a0, a1);
    case M_CSV_STRINGIFY:
        return csv_stringify(a0, a1);
    default:
        tandem_throw(tandem_error_new("csv: unknown method"));
        return V_UNDEF;
    }
}
