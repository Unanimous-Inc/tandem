// Local promotion: function-local allocas that never escape become SSA values
// (docs/without-llvm.md §1, pass 1).
//
// A slot is promoted when every use of its address is a load or store of one
// consistent scalar type, the slot is definitely initialised before any load on
// every path, and it lives in the entry block. The slot, its loads and its
// stores are removed and replaced by SSA values and phi nodes at the
// iterated dominance frontier. All other allocas stay memory slots.

#ifndef TANDEM_OPT_PROMOTE_H
#define TANDEM_OPT_PROMOTE_H

#include "ir.h"

// Promotes every promovable alloca in every defined function of `m`. Returns
// how many allocas were removed (promoted or dead). In a module whose runtime
// has the collector (std/alloc tiers), slots whose scalar type can hold a
// reference (i64 tagged values and ptr) are left as memory slots so their
// frame slot stays a GC root.
int ir_promote_allocas(IrModule *m);

// Core tier: there is no collector, so reference-typed slots are promoted too.
int ir_promote_allocas_no_gc(IrModule *m);

#endif
