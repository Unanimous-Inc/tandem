// Optimization pipeline for Tandem's own IR (docs/without-llvm.md §9, S5).
//
// Each pass hook has a weak fallback definition here, so a pass unit that is
// not in the build leaves the fallback in place and the pipeline records the
// pass as not implemented. The fallbacks also keep the built compiler free of
// undefined weak symbols, which the Darwin link gate refuses.

#include "opt.h"

#include <stdlib.h>
#include <string.h>

// Weak definitions, not weak references: the built compiler must carry no
// undefined weak symbol (the Darwin link gate in tests/tooling.sh), and a pass
// unit's strong definition replaces the matching fallback at link time. The
// counter each fallback bumps is how the pipeline knows the fallback body ran,
// which is what marks a pass with no linked unit as not implemented.
static unsigned opt_stub_hits[OPT_PASS_COUNT];

static OptPassResult opt_stub(IrModule *m, OptPass p) {
    (void)m;
    opt_stub_hits[p]++;
    return (OptPassResult){false, 0};
}

OptPassResult opt_promote(IrModule *m) __attribute__((weak));
OptPassResult opt_fold(IrModule *m) __attribute__((weak));
OptPassResult opt_inline(IrModule *m) __attribute__((weak));
OptPassResult opt_dce(IrModule *m) __attribute__((weak));
OptPassResult opt_bounds(IrModule *m) __attribute__((weak));
OptPassResult opt_narrow(IrModule *m) __attribute__((weak));

OptPassResult opt_promote(IrModule *m) { return opt_stub(m, OPT_PROMOTE); }
OptPassResult opt_fold(IrModule *m) { return opt_stub(m, OPT_FOLD); }
OptPassResult opt_inline(IrModule *m) { return opt_stub(m, OPT_INLINE); }
OptPassResult opt_dce(IrModule *m) { return opt_stub(m, OPT_DCE); }
OptPassResult opt_bounds(IrModule *m) { return opt_stub(m, OPT_BOUNDS); }
OptPassResult opt_narrow(IrModule *m) { return opt_stub(m, OPT_NARROW); }

typedef OptPassResult (*OptHook)(IrModule *m);

// Pipeline order. The array is indexed by OptPass.
static const struct {
    const char *name;
    const char *file;
    OptHook hook;
} pass_table[OPT_PASS_COUNT] = {
    [OPT_PROMOTE] = {"promote", "opt_promote.c", opt_promote},
    [OPT_FOLD] = {"fold", "opt_fold.c", opt_fold},
    [OPT_INLINE] = {"inline", "opt_inline.c", opt_inline},
    [OPT_DCE] = {"dce", "opt_dce.c", opt_dce},
    [OPT_BOUNDS] = {"bounds", "opt_bounds.c", opt_bounds},
    [OPT_NARROW] = {"narrow", "opt_narrow.c", opt_narrow},
};

// ---- pass table ----------------------------------------------------------

const char *opt_pass_name(OptPass p) {
    if ((int)p < 0 || p >= OPT_PASS_COUNT) return "?";
    return pass_table[p].name;
}

const char *opt_pass_file(OptPass p) {
    if ((int)p < 0 || p >= OPT_PASS_COUNT) return "?";
    return pass_table[p].file;
}

int opt_pass_from_name(const char *name) {
    if (!name) return -1;
    for (int p = 0; p < OPT_PASS_COUNT; p++)
        if (strcmp(name, pass_table[p].name) == 0) return p;
    return -1;
}

// ---- levels and options --------------------------------------------------

OptLevel opt_level_from_flag(const char *flag) {
    if (!flag) return OPT_LEVEL_3;
    if (strcmp(flag, "-O0") == 0) return OPT_LEVEL_0;
    if (strcmp(flag, "-O1") == 0) return OPT_LEVEL_1;
    if (strcmp(flag, "-O2") == 0) return OPT_LEVEL_2;
    if (strcmp(flag, "-O3") == 0) return OPT_LEVEL_3;
    if (strcmp(flag, "-Os") == 0) return OPT_LEVEL_2;
    return OPT_LEVEL_3;
}

uint32_t opt_level_mask(OptLevel level) {
    switch (level) {
    case OPT_LEVEL_0:
        return 0;
    case OPT_LEVEL_1:
        return (1u << OPT_PROMOTE) | (1u << OPT_FOLD) | (1u << OPT_DCE);
    case OPT_LEVEL_2:
    case OPT_LEVEL_3:
    default:
        return (1u << OPT_PASS_COUNT) - 1u;
    }
}

OptOptions opt_options_from_level(OptLevel level) {
    OptOptions o;
    o.level = level;
    o.pass_mask = opt_level_mask(level);
    o.trace = false;
    return o;
}

// TANDEM_OPT_PASSES: names separated by commas and/or whitespace. "all" keeps
// the level's set, "none" clears it; anything else replaces it with the named
// passes only. An unknown token is reported and ignored rather than silently
// dropping a pass a measurement asked for.
static void parse_pass_env(const char *spec, OptOptions *o) {
    const unsigned all = opt_level_mask(o->level);
    size_t i = 0;
    bool saw_name = false;
    uint32_t mask = 0;
    while (spec[i]) {
        while (spec[i] == ' ' || spec[i] == '\t' || spec[i] == ',' || spec[i] == '\n')
            i++;
        if (!spec[i]) break;
        size_t start = i;
        while (spec[i] && spec[i] != ' ' && spec[i] != '\t' && spec[i] != ',' &&
               spec[i] != '\n')
            i++;
        size_t len = i - start;
        if (len >= 24) {
            fprintf(stderr, "tandem: opt: unknown pass '%.*s' in TANDEM_OPT_PASSES\n",
                    (int)len, spec + start);
            continue;
        }
        char tok[24];
        memcpy(tok, spec + start, len);
        tok[len] = 0;
        if (strcmp(tok, "all") == 0) {
            mask |= all;
            saw_name = true;
        } else if (strcmp(tok, "none") == 0) {
            saw_name = true;
        } else {
            int p = opt_pass_from_name(tok);
            if (p < 0) {
                fprintf(stderr, "tandem: opt: unknown pass '%s' in TANDEM_OPT_PASSES\n",
                        tok);
                continue;
            }
            mask |= 1u << p;
            saw_name = true;
        }
    }
    if (saw_name) o->pass_mask = mask;
}

void opt_options_apply_env(OptOptions *o) {
    if (!o) return;
    const char *passes = getenv("TANDEM_OPT_PASSES");
    if (passes && *passes) parse_pass_env(passes, o);
    const char *trace = getenv("TANDEM_OPT_TRACE");
    if (trace && *trace && strcmp(trace, "0") != 0) o->trace = true;
}

// ---- pipeline ------------------------------------------------------------

void opt_pipeline_run(IrModule *m, const OptOptions *opts, OptResult *out) {
    OptOptions fallback;
    if (!opts) {
        fallback = opt_options_from_level(OPT_LEVEL_3);
        opts = &fallback;
    }
    OptResult local;
    memset(&local, 0, sizeof local);
    local.level = opts->level;
    for (int p = 0; p < OPT_PASS_COUNT; p++) {
        OptPassRecord *r = &local.rec[p];
        r->pass = (OptPass)p;
        r->enabled = ((opts->pass_mask >> p) & 1u) != 0;
        if (r->enabled) {
            unsigned before = opt_stub_hits[p];
            OptPassResult pr = pass_table[p].hook(m);
            r->implemented = opt_stub_hits[p] == before;
            if (r->implemented) {
                r->ran = true;
                r->changed = pr.changed;
                r->edits = pr.edits;
                local.nran++;
                if (pr.changed) local.nchanged++;
            }
        }
    }
    if (out) *out = local;
    if (opts->trace) opt_result_print(stderr, &local);
}

OptResult opt_optimize(IrModule *m, const char *opt_flag) {
    OptOptions o = opt_options_from_level(opt_level_from_flag(opt_flag));
    opt_options_apply_env(&o);
    OptResult r;
    opt_pipeline_run(m, &o, &r);
    return r;
}

// ---- recording -----------------------------------------------------------

static const char *level_flag(OptLevel level) {
    switch (level) {
    case OPT_LEVEL_0:
        return "-O0";
    case OPT_LEVEL_1:
        return "-O1";
    case OPT_LEVEL_2:
        return "-O2";
    case OPT_LEVEL_3:
    default:
        return "-O3";
    }
}

static void summary_append(char *buf, size_t cap, size_t *len, const char *s) {
    if (*len && *len + 1 < cap) buf[(*len)++] = ',';
    while (*s && *len + 1 < cap) buf[(*len)++] = *s++;
    if (cap) buf[*len < cap ? *len : cap - 1] = 0;
}

void opt_result_summary(const OptResult *r, char *buf, size_t cap) {
    if (!cap) return;
    buf[0] = 0;
    size_t len = 0;
    if (!r) {
        snprintf(buf, cap, "none");
        return;
    }
    for (int p = 0; p < OPT_PASS_COUNT; p++)
        if (r->rec[p].ran) summary_append(buf, cap, &len, pass_table[p].name);
    if (!len) snprintf(buf, cap, "none");
}

void opt_result_print(FILE *out, const OptResult *r) {
    if (!out || !r) return;
    const char *flag = level_flag(r->level);
    for (int p = 0; p < OPT_PASS_COUNT; p++) {
        const OptPassRecord *pr = &r->rec[p];
        if (pr->ran)
            fprintf(out, "tandem: opt %s: pass %s ran changed=%d edits=%u\n", flag,
                    pass_table[p].name, pr->changed ? 1 : 0, pr->edits);
        else if (!pr->enabled)
            fprintf(out, "tandem: opt %s: pass %s skipped (disabled)\n", flag,
                    pass_table[p].name);
        else
            fprintf(out, "tandem: opt %s: pass %s skipped (not implemented)\n", flag,
                    pass_table[p].name);
    }
    char ran[160], changed[160];
    opt_result_summary(r, ran, sizeof ran);
    changed[0] = 0;
    size_t len = 0;
    for (int p = 0; p < OPT_PASS_COUNT; p++)
        if (r->rec[p].ran && r->rec[p].changed)
            summary_append(changed, sizeof changed, &len, pass_table[p].name);
    if (!len) snprintf(changed, sizeof changed, "none");
    uint32_t edits = 0;
    for (int p = 0; p < OPT_PASS_COUNT; p++)
        if (r->rec[p].ran && r->rec[p].changed) edits += r->rec[p].edits;
    fprintf(out, "tandem: opt %s: passes=%s changed=%s edits=%u\n", flag, ran, changed,
            edits);
}
