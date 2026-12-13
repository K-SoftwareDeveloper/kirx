#pragma once

#include <optional>
#include <string>

namespace kirx::source {
class SourceManager;
}

namespace kirx::kir {
class Module;
}

namespace kirx::codegen {
// Experimental release-mode scalar subset. Reject unsupported KIR as a unit.
struct LlvmProgram {
    std::string ir;
    bool runtime = false;
};

std::optional<LlvmProgram> generate_llvm(const kir::Module& module,
                                         const source::SourceManager& sources);
} // namespace kirx::codegen
