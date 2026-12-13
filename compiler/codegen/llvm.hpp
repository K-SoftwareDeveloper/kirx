#pragma once

#include <optional>
#include <string>

namespace kirx::kir {
class Module;
}

namespace kirx::codegen {
// Experimental release-mode integer subset. Reject unsupported KIR as a unit.
std::optional<std::string> generate_llvm(const kir::Module& module);
} // namespace kirx::codegen
