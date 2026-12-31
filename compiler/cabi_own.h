#ifndef TANDEM_CABI_OWN_H
#define TANDEM_CABI_OWN_H

#include "tandemc.h"
#include "ast.h"

// Write the C boundary translation unit that calls the own backend's t_fn_*
// functions and exposes the module's C ABI surface.
void cabi_own_generate_shim(CAbiSurface *s, const char *header_include, Buf *out);

// Write the host-side wrappers for every `extern module` declaration in the
// program. Returns true when at least one wrapper was written.
bool cabi_own_generate_host_shim(Analyzed *a, Buf *out);

#endif
