// Compile-only proof that the runtime prototypes the x64_rt.c table is pinned
// against still match runtime/tandem.h. Kept in its own translation unit
// because runtime/tandem.h and compiler/ast.h (pulled in by x64.h) both define
// the annotation enum and cannot be included together.
#include "runtime/tandem.h"
#include "x64_rt_signatures.h"
