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
// Experimental release-mode backend. Reject unsupported KIR as a unit.
struct LlvmProgram {
    std::string ir;
    bool runtime = false;
    bool files = false;
    bool json = false;
    bool process = false;
    bool threads = false;
    // C++ ABI shims only; the Kirx program itself stays in LLVM IR.
    std::string cpp_bridge;
};

// Queried lazily only when the IR requires version-specific intrinsics.
using ClangVersion = unsigned (*)();
std::optional<LlvmProgram> generate_llvm(const kir::Module& module,
                                         const source::SourceManager& sources,
                                         ClangVersion clang_major = nullptr,
                                         std::string* reason = nullptr);
} // namespace kirx::codegen
