#pragma once

#include "codegen/llvm.hpp"
#include "diag/diagnostic.hpp"

#include <expected>
#include <filesystem>
#include <string>
#include <vector>

namespace kirx::driver {

[[nodiscard]] unsigned clang_major_version();
[[nodiscard]] std::expected<std::filesystem::path, diag::Diagnostic> find_llvm_clang();
[[nodiscard]] std::vector<std::string> llvm_runtime_macros(const codegen::LlvmProgram& program);

// Single-file build. Compile Kirx's IR with clang, and use the configured C++
// toolchain to compile any support code and link the native executable.
[[nodiscard]] std::expected<void, diag::Diagnostic>
compile_llvm(const codegen::LlvmProgram& program, const std::filesystem::path& ir,
             const std::filesystem::path& bridge, const std::filesystem::path& output,
             const std::filesystem::path& source_dir);

} // namespace kirx::driver
