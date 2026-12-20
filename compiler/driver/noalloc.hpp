#pragma once

#include "diag/diagnostic.hpp"
#include "kir/kir.hpp"
#include "sema/sema.hpp"

namespace kirx::driver {

bool has_noalloc(const sema::Analysis& analysis);
void check_noalloc(const kir::Module& module, diag::DiagnosticEngine& diagnostics);

} // namespace kirx::driver
