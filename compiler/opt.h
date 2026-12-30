// Optimization pipeline for Tandem's own IR (docs/without-llvm.md §1 and §9, S5).
//
// The passes run in the order the plan fixes, each in its own translation unit:
//
//   1. promote  compiler/opt_promote.c  local promotion (alloca slot -> SSA)
//   2. fold     compiler/opt_fold.c     constant and branch folding
//   3. inline   compiler/opt_inline.c   leaf inline (the #632 rule, in our IR)
//   4. dce      compiler/opt_dce.c      dead-code and unused-block removal
//   5. bounds   compiler/opt_bounds.c   range-based bounds-check elision
//   6. narrow   compiler/opt_narrow.c   loop-counter width narrowing
//
// A pass implements the hook declared at the bottom of this header in its own
// source file. opt.c holds a weak fallback definition for each hook, so the
// tree builds and the pipeline runs with any subset of the pass units present:
// a pass whose unit is not linked in leaves the fallback in place, is recorded
// as not implemented and skipped. The pipeline verifies the module after it
// runs (the driver owns verify-before too).
//
// Every pass is switchable. A level chooses a set and TANDEM_OPT_PASSES
// overrides that set per run, so a measurement can run one pass at a time and
// attribute a delta to it. opt_pipeline_run() records for every pass whether
// it was enabled, whether its unit is linked in, whether it ran, whether it
// changed the module and how many rewrites it reported. When tracing is on,
// opt_result_print() writes that record to stderr as one line per pass plus a
// summary line:
//
//   tandem: opt -O2: pass promote ran changed=0 edits=0
//   tandem: opt -O2: pass fold ran changed=1 edits=3
//   tandem: opt -O2: pass bounds skipped (not implemented)
//   tandem: opt -O2: pass narrow skipped (disabled)
//   tandem: opt -O2: passes=promote,fold changed=fold edits=3
//
// Levels (the -O flag the driver already accepts):
//
//   -O0   no passes: the frame-slot oracle
//   -O1   promote, fold, dce (the cheap local passes)
//   -O2   all six passes in the order above
//   -O3   all six (the same IR passes; -O2/-O3 differ in the emitter)
//   -Os   the same set as -O2
//
// Environment overrides, read by opt_options_apply_env() and opt_optimize():
//
//   TANDEM_OPT_PASSES  comma- or space-separated pass names ("promote", "fold",
//                      "inline", "dce", "bounds", "narrow") that replace the
//                      level's set for this run. "all" or an empty value keeps
//                      the level's set; "none" runs no pass. An unknown name is
//                      reported on stderr and ignored, never silently dropped.
//   TANDEM_OPT_TRACE   when set to a non-empty value other than "0", the
//                      driver prints the pass record to stderr.
//
// A pass hook must leave the module valid IR when it returns. It reports
// `changed` only when it modified the module, and may count its edits for the
// record (0 when it does not count).

#ifndef TANDEM_OPT_H
#define TANDEM_OPT_H

#include "ir.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef enum {
    OPT_LEVEL_0 = 0,
    OPT_LEVEL_1,
    OPT_LEVEL_2,
    OPT_LEVEL_3
} OptLevel;

typedef enum {
    OPT_PROMOTE = 0,
    OPT_FOLD,
    OPT_INLINE,
    OPT_DCE,
    OPT_BOUNDS,
    OPT_NARROW,
    OPT_PASS_COUNT
} OptPass;

typedef struct OptPassResult {
    bool changed;   // the pass modified the module
    uint32_t edits; // pass-specific rewrite count; 0 when not counted
} OptPassResult;

typedef struct OptOptions {
    OptLevel level;
    uint32_t pass_mask; // bit (1u << OptPass) for every enabled pass
    bool trace;         // print the record to stderr when the pipeline runs
} OptOptions;

typedef struct OptPassRecord {
    OptPass pass;
    bool enabled;     // selected by the level or TANDEM_OPT_PASSES
    bool implemented; // its hook is linked in (not the weak fallback)
    bool ran;         // enabled and implemented: the hook was invoked
    bool changed;     // the hook reported a change
    uint32_t edits;   // the hook's rewrite count
} OptPassRecord;

typedef struct OptResult {
    OptLevel level;
    OptPassRecord rec[OPT_PASS_COUNT]; // indexed by OptPass, pipeline order
    uint32_t nran;
    uint32_t nchanged;
} OptResult;

// ---- pass table ----------------------------------------------------------

const char *opt_pass_name(OptPass p); // "promote", "fold", ...
const char *opt_pass_file(OptPass p); // "opt_promote.c", ...
int opt_pass_from_name(const char *name); // -1 when unknown

// ---- levels and options --------------------------------------------------

// "-O0" .. "-O3", "-Os"; NULL or an unknown flag gives -O3, the driver default.
OptLevel opt_level_from_flag(const char *flag);

// The pass set a level enables: 0 at -O0, promote|fold|dce at -O1, all six at
// -O2 and -O3 (and -Os -> -O2).
uint32_t opt_level_mask(OptLevel level);

OptOptions opt_options_from_level(OptLevel level);

// Applies TANDEM_OPT_PASSES and TANDEM_OPT_TRACE to `o`. Reads the environment
// on every call, so a test can change it with setenv between runs.
void opt_options_apply_env(OptOptions *o);

// ---- pipeline ------------------------------------------------------------

// Runs the enabled passes in canonical order over `m`. Fills `out` when
// non-NULL. Prints the trace to stderr when o->trace is set. A failing pass
// hook is not a thing the IR has; hooks return a result, never an error.
void opt_pipeline_run(IrModule *m, const OptOptions *o, OptResult *out);

// The driver entry: level from `opt_flag` ("-O0".."-O3", "-Os"), environment
// overrides applied, pipeline run, trace printed when requested. Returns the
// record by value so a caller can inspect or log it.
OptResult opt_optimize(IrModule *m, const char *opt_flag);

// Writes the record in the trace format above to `out`.
void opt_result_print(FILE *out, const OptResult *r);

// A one-line summary of the pass set that ran ("promote,fold" or "none") into
// `buf`; used by the trace and by callers that record the pipeline in a log.
void opt_result_summary(const OptResult *r, char *buf, size_t cap);

// ---- pass hooks (one per pass unit) --------------------------------------
//
// Each hook is declared here with ordinary linkage. opt.c defines a weak
// fallback for it, so a pass unit defines its hook with the signature below
// and the strong definition replaces the fallback at link time; leaving the
// unit out of the build is fine and the pass is then skipped and recorded as
// not implemented.

OptPassResult opt_promote(IrModule *m); // opt_promote.c: local promotion
OptPassResult opt_fold(IrModule *m);    // opt_fold.c: constant/branch folding
OptPassResult opt_inline(IrModule *m);  // opt_inline.c: leaf inline
OptPassResult opt_dce(IrModule *m);     // opt_dce.c: dead-code elimination
OptPassResult opt_bounds(IrModule *m);  // opt_bounds.c: bounds-check elision
OptPassResult opt_narrow(IrModule *m);  // opt_narrow.c: counter narrowing

#endif
