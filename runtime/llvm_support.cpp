// C ABI helpers for operations whose observable behavior must match the C++ backend.
#include "kirx/format.hpp"
#include "kirx/panic.hpp"

#include <cstdio>
#include <memory>
#include <unordered_set>
#include <vector>

namespace {
template <class T>
void print_float(T value) {
    std::array<char, kirx::rt::detail::kFloatBufferSize> buffer{};
    const auto text = kirx::rt::detail::float_text(value, buffer);
    std::fwrite(text.data(), 1, text.size(), stdout);
}
} // namespace

extern "C" void kirx_print_f32(float value) {
    print_float(value);
}

extern "C" void kirx_print_f64(double value) {
    print_float(value);
}

extern "C" [[noreturn]] void kirx_div_zero(int remainder, const char* path, std::uint32_t line) {
    if (remainder != 0) {
        kirx::rt::panic_at(KIRX_MSG("0 で割った余りを求めた", "remainder by zero"), path, line);
    }
    kirx::rt::panic_at(KIRX_MSG("0 で割った", "division by zero"), path, line);
}

extern "C" [[noreturn]] void kirx_array_bounds(int negative, const char* path, std::uint32_t line) {
    if (negative != 0) {
        kirx::rt::panic_at(KIRX_MSG("配列の添字が負の数", "array index is negative"), path, line);
    }
    kirx::rt::panic_at(KIRX_MSG("配列の添字が範囲外", "array index out of range"), path, line);
}

namespace {
using Text = kirx::rt::String;

// Immutable handles stay valid across calls and copies of LLVM aggregates.
// A zero-initialized field represents the empty string.
const Text& string_value(const Text* value) {
    static const Text empty;
    return value ? *value : empty;
}

std::vector<std::unique_ptr<Text>> strings;
std::unordered_set<const Text*> live;

const Text* keep(Text value) {
    if (value.size() == 0) {
        return nullptr;
    }
    return strings.emplace_back(std::make_unique<Text>(std::move(value))).get();
}

template <class T>
const Text* formatted(T value, const char* pattern) {
    if (*pattern == '\0') {
        return keep(kirx::rt::interpolate(value));
    }
    return keep(Text{std::vformat(pattern, std::make_format_args(value))});
}
} // namespace

// Only collect allocations made since entering the loop. Caller values
// and temporaries that predate the checkpoint cannot be invalidated.
extern "C" std::uint64_t kirx_text_checkpoint() {
    return strings.size();
}

extern "C" void kirx_text_mark(const Text* value) {
    if (value) {
        live.insert(value);
    }
}

extern "C" void kirx_text_collect(std::uint64_t checkpoint) {
    auto end = static_cast<std::size_t>(checkpoint);
    for (auto i = end; i < strings.size(); ++i) {
        if (live.contains(strings[i].get())) {
            if (end != i) {
                strings[end] = std::move(strings[i]);
            }
            ++end;
        }
    }
    strings.resize(end);
    live.clear();
}

extern "C" const Text* kirx_text(const char* bytes, std::uint64_t size) {
    return keep(Text{std::string_view{bytes, static_cast<std::size_t>(size)}});
}

extern "C" const Text* kirx_concat(const Text* a, const Text* b) {
    if (!a) {
        return b;
    }
    if (!b) {
        return a;
    }
    return keep(*a + *b);
}

extern "C" int kirx_compare(const Text* a, const Text* b) {
    return string_value(a).view().compare(string_value(b).view());
}

extern "C" int kirx_contains(const Text* a, const Text* b) {
    return string_value(a).view().contains(string_value(b).view());
}

extern "C" int kirx_length(const Text* a) {
    return kirx::rt::len(string_value(a));
}

extern "C" void kirx_print_text(const Text* a) {
    if (a) {
        std::fwrite(a->view().data(), 1, a->size(), stdout);
    }
}

extern "C" const Text* kirx_fmt_text(const Text* a, const char* pattern) {
    return formatted(string_value(a), pattern);
}

extern "C" const Text* kirx_fmt_char(std::uint32_t a, const char* pattern) {
    return formatted(kirx::rt::to_string(static_cast<char32_t>(a)), pattern);
}

extern "C" const Text* kirx_fmt_bool(int a, const char* pattern) {
    return formatted(a != 0, pattern);
}

extern "C" const Text* kirx_fmt_signed(std::int64_t a, const char* pattern) {
    return formatted(a, pattern);
}

extern "C" const Text* kirx_fmt_unsigned(std::uint64_t a, const char* pattern) {
    return formatted(a, pattern);
}

extern "C" const Text* kirx_fmt_f32(float a, const char* pattern) {
    return formatted(a, pattern);
}

extern "C" const Text* kirx_fmt_f64(double a, const char* pattern) {
    return formatted(a, pattern);
}
