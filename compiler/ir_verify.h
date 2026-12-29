// Verifier for Tandem's own typed SSA IR (docs/without-llvm.md §1).
//
// `ir_verify` checks a module before any pass or code generator runs and
// refuses malformed IR with one named diagnostic in `IrVerifyError`. It never
// mutates the module.
//
// Diagnostics (the stable names a refusal case matches):
//
//   opcode            an instruction has an unknown opcode
//   empty-function    a defined function has no blocks
//   entry-block       the entry block has a predecessor
//   duplicate-block   two blocks of one function share a label
//   terminator        a block is empty, does not end in a terminator, or has
//                     an instruction after its terminator
//   phi-placement     a phi appears after a non-phi instruction
//   result-type       an instruction that must produce a value does not, or
//                     one that must not produce a value does
//   duplicate-value   two definitions share a value id
//   value-id          a parameter value id is not its declaration index
//   undefined-value   an operand names a value that is never defined
//   use-before-def    an operand names a value defined later in the same block
//   dominance         an operand is defined in a block that does not dominate
//                     the use (or the phi arm's predecessor)
//   operand-type      an operand's type is not what the instruction requires
//   phi-predecessor   a phi's arms do not match the block's predecessors
//   branch-target     a branch, switch or phi names a block not in the function
//   switch-case       duplicate or malformed switch case
//   call-arity        a call's argument count does not match its signature
//   call-signature    a direct call names a function not declared, or carries
//                     a signature that disagrees with the declaration
//   call-arg-type     an argument's type does not match the signature
//   alignment         an alignment is not a power of two, or exceeds the
//                     access width
//   alloca-block      an alloca is not in the entry block
//   undeclared-global a global address names a symbol the module lacks
//   flags             a call carries an unknown flag bit

#ifndef TANDEM_IR_VERIFY_H
#define TANDEM_IR_VERIFY_H

#include "ir.h"

typedef struct IrVerifyError {
    char diag[40];   // stable diagnostic name, e.g. "operand-type"
    char func[128];  // function name, or "" for a module-level refusal
    char block[128]; // block label, or ""
    char msg[256];   // human-readable detail
} IrVerifyError;

// Returns true when `m` verifies. On refusal fills `err` (when non-NULL) and
// returns false.
bool ir_verify(const IrModule *m, IrVerifyError *err);

// Writes the refusal to `out` as
//   tandem: ir verify: <func>: <block>: <diag>: <msg>
// (omitting the empty func/block segments).
void ir_verify_report(FILE *out, const IrVerifyError *err);

// `tandem ir --verify <file.ir>`: parse canonical text, verify it, and print
// the canonical text when it verifies. A parse refusal or a verifier refusal
// exits 1; an unreadable file exits 2.
int ir_verify_command(const char *path);

// `tandem ir --verify <file.ir>`: parse canonical text, verify it, and print
// the canonical text when it verifies. A parse refusal or a verifier refusal
// exits 1; an unreadable file exits 2.
int ir_verify_command(const char *path);

#endif
