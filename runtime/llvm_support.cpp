// C ABI helpers for operations whose observable behavior must match the C++ backend.
#include "kirx/format.hpp"
#include "kirx/list.hpp"
#include "kirx/panic.hpp"
#include "kirx/text_math.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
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

std::mutex arena_lock;
thread_local bool worker = false;
// A scope may still have workers allocating strings while its caller is running.
thread_local unsigned scope_depth = 0;
std::vector<std::unique_ptr<Text>> strings;
std::unordered_set<const Text*> live;
// C code may invoke an exported callback on its own threads, for which
// ThreadScope cannot guarantee the text arena is quiescent.
std::atomic<bool> c_callbacks{false};

bool skip_text_collection() {
    return worker || scope_depth || c_callbacks.load(std::memory_order_acquire);
}

const Text* keep(Text value) {
    if (value.size() == 0) {
        return nullptr;
    }
    std::lock_guard guard(arena_lock);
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
extern "C" void kirx_register_c_callback() {
    std::lock_guard guard(arena_lock);
    c_callbacks.store(true, std::memory_order_release);
}

extern "C" std::uint64_t kirx_text_checkpoint() {
    if (skip_text_collection()) {
        return 0;
    }
    std::lock_guard guard(arena_lock);
    return skip_text_collection() ? 0 : strings.size();
}

extern "C" void kirx_text_mark(const Text* value) {
    if (skip_text_collection()) {
        return;
    }
    if (value) {
        live.insert(value);
    }
}

extern "C" void kirx_text_collect(std::uint64_t checkpoint) {
    if (skip_text_collection()) {
        return;
    }
    // Serialize collection with publishing callbacks and allocating text.
    std::lock_guard guard(arena_lock);
    if (skip_text_collection()) {
        live.clear();
        return;
    }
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

namespace {
// Each slot is aligned for the scalar and aggregate types emitted by this backend.
// Handles remain stable even when a push grows the outer vector.
using Slot = std::vector<std::uint64_t>;

struct ListStorage {
    std::vector<Slot> items;
    std::vector<Slot> keys; // Maps keep keys and values at matching sorted positions.
    std::atomic<bool> shared{false};
    bool nested = false;
};

std::vector<std::unique_ptr<ListStorage>> lists;

// Nested handles reside inside byte-copied element storage.
ListStorage* read_list(const void* slot) {
    ListStorage* value = nullptr;
    std::memcpy(&value, slot, sizeof(value));
    return value;
}

ListStorage* writable(void* slot) {
    auto* previous = read_list(slot);
    if (previous && !previous->shared) {
        return previous;
    }
    std::lock_guard guard(arena_lock);
    auto& result = lists.emplace_back(std::make_unique<ListStorage>());
    if (previous) {
        result->items = previous->items;
        result->keys = previous->keys;
        result->nested = previous->nested;
        if (result->nested) {
            for (auto& item : result->items) {
                ListStorage* child = nullptr;
                std::memcpy(&child, item.data(), sizeof(child));
                if (child) {
                    child->shared = true;
                }
            }
        }
    }
    auto* handle = result.get();
    std::memcpy(slot, &handle, sizeof(handle));
    return handle;
}
} // namespace

extern "C" void kirx_list_share(ListStorage* list) {
    if (list) {
        list->shared = true;
    }
}

extern "C" int kirx_list_len(const ListStorage* list) {
    return list ? static_cast<int>(list->items.size()) : 0;
}

extern "C" void* kirx_list_push(void* slot, std::uint64_t size, int nested) {
    auto* list = writable(slot);
    list->nested = nested != 0;
    if (list->items.size() >= static_cast<std::size_t>(INT32_MAX)) {
        kirx::rt::panic(KIRX_MSG("長さが int に収まらない", "length does not fit in int"));
    }
    return list->items.emplace_back(std::max<std::uint64_t>(1, (size + 7) / 8)).data();
}

extern "C" void* kirx_list_at(void* slot, std::uint64_t index, int sign, int write,
                              const char* path, int line) {
    if (sign && index > INT64_MAX) {
        kirx::rt::panic_at(KIRX_MSG("リストの添字が負の数", "list index is negative"), path, line);
    }
    if (auto* current = read_list(slot); !current || index >= current->items.size()) {
        kirx::rt::panic_at(KIRX_MSG("リストの添字が範囲外", "list index out of range"), path, line);
    }
    auto* list = write ? writable(slot) : read_list(slot);
    return list->items[index].data();
}

extern "C" void kirx_list_pop(void* slot, void* out, std::uint64_t size, const char* path,
                              int line) {
    if (auto* current = read_list(slot); !current || current->items.empty()) {
        kirx::rt::panic_at(KIRX_MSG("空のリストから pop しようとした", "pop from an empty list"),
                           path, line);
    }
    auto& items = writable(slot)->items;
    std::memcpy(out, items.back().data(), size);
    items.pop_back();
}

extern "C" const void* kirx_list_item(const ListStorage* list, int index) {
    return list->items[index].data();
}

extern "C" ListStorage* kirx_split(const Text* input, const Text* sep, const char* path, int line) {
    if (!sep || !sep->size()) {
        kirx::rt::panic_at(
            KIRX_MSG("split の区切りが空文字列", "split separator is an empty string"), path, line);
    }
    ListStorage* list = nullptr;
    auto parts = kirx::rt::split(string_value(input), *sep);
    for (const auto& part : parts) {
        auto* value = keep(part);
        std::memcpy(kirx_list_push(&list, sizeof(value), 0), &value, sizeof(value));
    }
    return list;
}

extern "C" ListStorage* kirx_chars(const Text* input) {
    ListStorage* list = nullptr;
    for (auto value : kirx::rt::chars(string_value(input))) {
        std::memcpy(kirx_list_push(&list, sizeof(value), 0), &value, sizeof(value));
    }
    return list;
}

extern "C" std::uint32_t kirx_char(std::uint64_t value, const char* path, int line) {
    if (!kirx::rt::convert_detail::is_scalar_value(value)) {
        kirx::rt::panic_at(
            KIRX_MSG("char に変換できない値（Unicode のスカラ値ではない）",
                     "value cannot be converted to char (not a Unicode scalar value)"),
            path, line);
    }
    return static_cast<std::uint32_t>(value);
}

namespace {
// Sets share the list representation so items() can hand out a COW snapshot.
// The key tag is the signed byte width (negative for signed integers), or zero for text.
template <class T>
T read_key(const void* data) {
    T value;
    std::memcpy(&value, data, sizeof(value));
    return value;
}

template <class T>
int compare_keys(const void* a, const void* b) {
    auto x = read_key<T>(a);
    auto y = read_key<T>(b);
    return (x > y) - (x < y);
}

int key_order(const void* a, const void* b, int tag) {
    switch (tag) {
        case 0:
            return kirx_compare(read_key<const Text*>(a), read_key<const Text*>(b));
        case -1:
            return compare_keys<std::int8_t>(a, b);
        case -2:
            return compare_keys<std::int16_t>(a, b);
        case -4:
            return compare_keys<std::int32_t>(a, b);
        case -8:
            return compare_keys<std::int64_t>(a, b);
        case 1:
            return compare_keys<std::uint8_t>(a, b);
        case 2:
            return compare_keys<std::uint16_t>(a, b);
        case 4:
            return compare_keys<std::uint32_t>(a, b);
        case 8:
            return compare_keys<std::uint64_t>(a, b);
        default:
            std::abort();
    }
}
} // namespace

extern "C" int kirx_set_operation(void* slot, const void* key, int tag, int operation) {
    auto* current = read_list(slot);
    std::ptrdiff_t index = 0;
    bool found = false;
    if (current) {
        auto& items = current->items;
        auto it = std::lower_bound(items.begin(), items.end(), key,
                                   [tag](const Slot& item, const void* target) {
                                       return key_order(item.data(), target, tag) < 0;
                                   });
        index = it - items.begin();
        found = it != items.end() && key_order(it->data(), key, tag) == 0;
    }
    // 0 queries membership, +1 inserts, -1 removes.
    if (operation == 0) {
        return found;
    }
    const bool insert = operation > 0;
    // Duplicate inserts and absent removals must not detach the buffer.
    if (found == insert) {
        return 0;
    }
    auto& items = writable(slot)->items;
    if (insert) {
        if (items.size() >= static_cast<std::size_t>(INT32_MAX)) {
            kirx::rt::panic(KIRX_MSG("長さが int に収まらない", "length does not fit in int"));
        }
        Slot value(1);
        std::memcpy(value.data(), key,
                    tag == 0 ? sizeof(const Text*) : static_cast<std::size_t>(std::abs(tag)));
        items.insert(items.begin() + index, std::move(value));
    } else {
        items.erase(items.begin() + index);
    }
    return 1;
}

// Operation numbers mirror MapAccess in the IR emitter.
extern "C" void* kirx_map_access(void* slot, const void* key, int tag, int operation,
                                 std::uint64_t size, int nested, const char* path, int line,
                                 void (*drop)(void*)) {
    enum { Lookup, Read, Write, Upsert, Remove };

    auto* current = read_list(slot);
    std::ptrdiff_t pos = 0;
    bool found = false;
    if (current) {
        const auto& keys = current->keys;
        auto it = std::lower_bound(keys.begin(), keys.end(), key,
                                   [tag](const Slot& entry, const void* target) {
                                       return key_order(entry.data(), target, tag) < 0;
                                   });
        pos = it - keys.begin();
        found = it != keys.end() && key_order(it->data(), key, tag) == 0;
    }
    if (!found && operation != Upsert) {
        if (operation == Lookup || operation == Remove) {
            return nullptr;
        }
        kirx::rt::panic_at(KIRX_MSG("辞書にキーがない", "key not found in map"), path, line);
    }
    if (operation == Lookup || operation == Read) {
        return current->items[pos].data();
    }
    auto* map = writable(slot);
    if (operation == Remove) {
        if (drop) {
            drop(map->items[pos].data());
        }
        map->keys.erase(map->keys.begin() + pos);
        map->items.erase(map->items.begin() + pos);
        return map;
    }
    if (!found) {
        if (map->items.size() >= static_cast<std::size_t>(INT32_MAX)) {
            kirx::rt::panic_at(KIRX_MSG("長さが int に収まらない", "length does not fit in int"),
                               path, line);
        }
        Slot stored(1);
        std::memcpy(stored.data(), key,
                    tag == 0 ? sizeof(const Text*) : static_cast<std::size_t>(std::abs(tag)));
        map->keys.insert(map->keys.begin() + pos, std::move(stored));
        map->items.emplace(map->items.begin() + pos, std::max<std::uint64_t>(1, (size + 7) / 8));
        map->nested = nested != 0;
    }
    return map->items[pos].data();
}

extern "C" ListStorage* kirx_map_snapshot(const ListStorage* map, int keys) {
    if (!map) {
        return nullptr;
    }
    ListStorage* result = nullptr;
    writable(&result);
    result->items = keys ? map->keys : map->items;
    result->nested = !keys && map->nested;
    if (result->nested) {
        for (const auto& item : result->items) {
            kirx_list_share(read_list(item.data()));
        }
    }
    return result;
}

extern "C" [[noreturn]] void kirx_unwrap_fail(int kind, const Text* message, const char* path,
                                              int line) {
    if (kind == 0) {
        kirx::rt::panic_at(
            KIRX_MSG("null の値に unwrap() を呼んだ", "called unwrap() on a null value"), path,
            line);
    }
    if (kind == 1) {
        kirx::rt::panic_at(
            KIRX_MSG("Err の値に unwrap() を呼んだ", "called unwrap() on an Err value"), path,
            line);
    }
    if (kind == 2) {
        kirx::rt::panic_at(
            KIRX_MSG("Ok の値に unwrap_err() を呼んだ", "called unwrap_err() on an Ok value"), path,
            line);
    }
    kirx::rt::panic_at(string_value(message).view(), path, line);
}

// Stable storage for reference objects and escaping closure environments.
extern "C" void* kirx_allocate(std::uint64_t bytes) {
    static std::vector<Slot> objects;
    std::lock_guard guard(arena_lock);
    return objects.emplace_back(bytes / 8 + 1).data();
}

namespace {
using Drop = void (*)(void*);

// Payload addresses remain stable until shutdown, including after the last strong
// reference is gone. A weak field can therefore test the count without an ABA race.
struct ObjectHeader {
    std::atomic<std::uint64_t> strong{1};
    Drop drop;
    std::uint64_t tag; // immediately precedes the payload, including on 32-bit targets
};

static_assert(offsetof(ObjectHeader, tag) + sizeof(std::uint64_t) == sizeof(ObjectHeader));

ObjectHeader& header(void* payload) {
    return *(static_cast<ObjectHeader*>(payload) - 1);
}
} // namespace

extern "C" void* kirx_object(std::uint64_t bytes, std::uint64_t tag, Drop drop) {
    auto* object = new (kirx_allocate(sizeof(ObjectHeader) + bytes)) ObjectHeader{1, drop, tag};
    return object + 1;
}

extern "C" void kirx_retain(void* payload) {
    if (payload) {
        header(payload).strong.fetch_add(1, std::memory_order_relaxed);
    }
}

extern "C" void kirx_release(void* payload) {
    if (payload) {
        auto& object = header(payload);
        if (object.strong.fetch_sub(1, std::memory_order_acq_rel) == 1 && object.drop) {
            object.drop(payload);
        }
    }
}

extern "C" void* kirx_weak_lock(void* payload) {
    if (payload) {
        auto& count = header(payload).strong;
        auto n = count.load();
        while (n != 0) {
            if (count.compare_exchange_weak(n, n + 1)) {
                return payload;
            }
        }
    }
    return nullptr;
}

// A copied collection owns its own references even while it shares storage.
// Copy-on-write can split the backing allocation without changing ownership.
extern "C" void kirx_visit(ListStorage* list, Drop visit) {
    if (list) {
        for (auto& item : list->items) {
            visit(item.data());
        }
    }
}

using Transform = void (*)(void*, void*, const void*, void*);

extern "C" void* kirx_transform(ListStorage* input, void* fn, void* env, Transform apply, void* acc,
                                std::uint64_t size, int mode, int parallel) {
    enum { Map, Filter, Each, Reduce, FindTrue, FindFalse };

    if (!input || input->items.empty()) {
        return nullptr;
    }
    if (mode == FindTrue || mode == FindFalse) {
        for (auto& item : input->items) {
            std::uint8_t flag = 0;
            apply(fn, env, item.data(), &flag);
            if ((flag != 0) == (mode == FindTrue)) {
                return item.data();
            }
        }
        return nullptr;
    }
    auto n = input->items.size();
    ListStorage* result = nullptr;
    std::vector<std::uint8_t> keep_flags;
    if (mode == Filter) {
        keep_flags.resize(n);
    }
    if (mode == Map) {
        writable(&result)->items.resize(n, Slot(std::max<std::uint64_t>(1, (size + 7) / 8)));
    }
    auto run = [&](std::size_t begin, std::size_t end, void* accumulator) {
        for (auto i = begin; i < end; ++i) {
            void* dest = accumulator;
            if (mode == Filter) {
                dest = &keep_flags[i];
            }
            if (mode == Map) {
                dest = result->items[i].data();
            }
            apply(fn, env, input->items[i].data(), dest);
        }
    };
    if (parallel && !worker && n >= 256) {
        // Assign disjoint ranges and join before compacting in source order.
        auto count = std::min<std::size_t>(
            (n + 127) / 128, std::clamp(std::thread::hardware_concurrency(), 1u, 16u));
        std::vector<Slot> partials;
        if (mode == Reduce) {
            partials.resize(count, Slot(std::max<std::uint64_t>(1, (size + 7) / 8)));
            for (auto& part : partials) {
                std::memcpy(part.data(), acc, size);
            }
        }
        std::vector<std::thread> threads;
        threads.reserve(count);
        for (std::size_t k = 0; k < count; ++k) {
            threads.emplace_back([&, k] {
                worker = true;
                run(n * k / count, n * (k + 1) / count, mode == Reduce ? partials[k].data() : acc);
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }
        // Match the native backend's input order for associative, noncommutative folds.
        for (auto& part : partials) {
            apply(fn, env, part.data(), acc);
        }
    } else {
        run(0, n, acc);
    }
    if (mode == Filter) {
        auto& items = writable(&result)->items;
        for (std::size_t i = 0; i < n; ++i) {
            if (keep_flags[i]) {
                items.push_back(input->items[i]);
            }
        }
    }
    return result;
}

using Compare = int (*)(void*, void*, const void*, const void*);

extern "C" ListStorage* kirx_sorted(ListStorage* input, void* fn, void* env, Compare less) {
    ListStorage* copy = input;
    auto& items = writable(&copy)->items;
    std::stable_sort(items.begin(), items.end(), [&](const Slot& a, const Slot& b) {
        return less(fn, env, a.data(), b.data()) != 0;
    });
    return copy;
}

// Bridge opaque string and list handles to the same library used by generated C++.
template <class T>
static ListStorage* export_list(const kirx::rt::List<T>& values) {
    ListStorage* list = nullptr;
    for (const auto& item : values) {
        if constexpr (std::is_same_v<T, Text>) {
            auto* ptr = keep(item);
            std::memcpy(kirx_list_push(&list, sizeof(ptr), 0), &ptr, sizeof(ptr));
        } else {
            std::memcpy(kirx_list_push(&list, sizeof(T), 0), &item, sizeof(T));
        }
    }
    return list;
}

template <class T>
static kirx::rt::List<T> import_list(const ListStorage* list) {
    kirx::rt::List<T> out;
    if (list) {
        for (auto& slot : list->items) {
            if constexpr (std::is_same_v<T, Text>) {
                const Text* ptr = nullptr;
                std::memcpy(&ptr, slot.data(), sizeof(ptr));
                out.push(string_value(ptr));
            } else {
                T item{};
                std::memcpy(&item, slot.data(), sizeof(item));
                out.push(item);
            }
        }
    }
    return out;
}

extern "C" const Text* kirx_native_str_trim(const Text* a) {
    return keep(kirx::rt::str_trim(string_value(a)));
}

extern "C" const Text* kirx_native_str_trim_start(const Text* a) {
    return keep(kirx::rt::str_trim_start(string_value(a)));
}

extern "C" const Text* kirx_native_str_trim_end(const Text* a) {
    return keep(kirx::rt::str_trim_end(string_value(a)));
}

extern "C" int kirx_native_str_starts_with(const Text* a, const Text* b) {
    return kirx::rt::str_starts_with(string_value(a), string_value(b));
}

extern "C" int kirx_native_str_ends_with(const Text* a, const Text* b) {
    return kirx::rt::str_ends_with(string_value(a), string_value(b));
}

extern "C" int kirx_native_str_find(const Text* a, const Text* b, std::int32_t* out) {
    auto result = kirx::rt::str_find(string_value(a), string_value(b));
    if (!result) {
        return 0;
    }
    *out = *result;
    return 1;
}

extern "C" const Text* kirx_native_str_replace(const Text* a, const Text* b, const Text* c) {
    return keep(kirx::rt::str_replace(string_value(a), string_value(b), string_value(c)));
}

extern "C" const Text* kirx_native_str_to_upper(const Text* a) {
    return keep(kirx::rt::str_to_upper(string_value(a)));
}

extern "C" const Text* kirx_native_str_to_lower(const Text* a) {
    return keep(kirx::rt::str_to_lower(string_value(a)));
}

extern "C" const Text* kirx_native_str_repeat(const Text* a, std::int32_t b) {
    return keep(kirx::rt::str_repeat(string_value(a), b));
}

extern "C" const Text* kirx_native_str_slice(const Text* a, std::int32_t b, std::int32_t c) {
    return keep(kirx::rt::str_slice(string_value(a), b, c));
}

extern "C" ListStorage* kirx_native_str_lines(const Text* a) {
    return export_list(kirx::rt::str_lines(string_value(a)));
}

extern "C" int kirx_native_str_is_empty(const Text* a) {
    return kirx::rt::str_is_empty(string_value(a));
}

extern "C" ListStorage* kirx_native_str_bytes(const Text* a) {
    return export_list(kirx::rt::str_bytes(string_value(a)));
}

extern "C" ListStorage* kirx_native_str_c_bytes(const Text* a) {
    return export_list(kirx::rt::str_c_bytes(string_value(a)));
}

extern "C" int kirx_native_bytes_utf8(ListStorage* a, const Text** out) {
    auto result = kirx::rt::bytes_utf8(import_list<std::uint8_t>(a));
    if (!result) {
        return 0;
    }
    *out = keep(*result);
    return 1;
}

extern "C" int kirx_native_str_parse_int(const Text* a, std::int32_t* out) {
    auto result = kirx::rt::str_parse_int(string_value(a));
    if (!result) {
        return 0;
    }
    *out = *result;
    return 1;
}

extern "C" int kirx_native_str_parse_float(const Text* a, double* out) {
    auto result = kirx::rt::str_parse_float(string_value(a));
    if (!result) {
        return 0;
    }
    *out = *result;
    return 1;
}

extern "C" const Text* kirx_native_str_join(ListStorage* a, const Text* b) {
    return keep(kirx::rt::str_join(import_list<Text>(a), string_value(b)));
}

extern "C" int kirx_native_char_is_digit(std::uint32_t a) {
    return kirx::rt::char_is_digit(a);
}

extern "C" int kirx_native_char_is_alpha(std::uint32_t a) {
    return kirx::rt::char_is_alpha(a);
}

extern "C" int kirx_native_char_is_whitespace(std::uint32_t a) {
    return kirx::rt::char_is_whitespace(a);
}

extern "C" std::uint32_t kirx_native_char_to_upper(std::uint32_t a) {
    return kirx::rt::char_to_upper(a);
}

extern "C" std::uint32_t kirx_native_char_to_lower(std::uint32_t a) {
    return kirx::rt::char_to_lower(a);
}

extern "C" const Text* kirx_native_char_to_string(std::uint32_t a) {
    return keep(kirx::rt::char_to_string(a));
}

extern "C" double kirx_native_math_sqrt_double(double a) {
    return kirx::rt::math_sqrt(a);
}

extern "C" double kirx_native_math_pow_double(double a, double b) {
    return kirx::rt::math_pow(a, b);
}

extern "C" double kirx_native_math_exp_double(double a) {
    return kirx::rt::math_exp(a);
}

extern "C" double kirx_native_math_log_double(double a) {
    return kirx::rt::math_log(a);
}

extern "C" double kirx_native_math_log10_double(double a) {
    return kirx::rt::math_log10(a);
}

extern "C" double kirx_native_math_sin_double(double a) {
    return kirx::rt::math_sin(a);
}

extern "C" double kirx_native_math_cos_double(double a) {
    return kirx::rt::math_cos(a);
}

extern "C" double kirx_native_math_tan_double(double a) {
    return kirx::rt::math_tan(a);
}

extern "C" double kirx_native_math_atan2_double(double a, double b) {
    return kirx::rt::math_atan2(a, b);
}

extern "C" double kirx_native_math_floor_double(double a) {
    return kirx::rt::math_floor(a);
}

extern "C" double kirx_native_math_ceil_double(double a) {
    return kirx::rt::math_ceil(a);
}

extern "C" double kirx_native_math_round_double(double a) {
    return kirx::rt::math_round(a);
}

extern "C" std::int32_t kirx_native_math_abs_i32(std::int32_t a) {
    return kirx::rt::math_abs(a);
}

extern "C" std::int64_t kirx_native_math_abs_i64(std::int64_t a) {
    return kirx::rt::math_abs(a);
}

extern "C" double kirx_native_math_abs_double(double a) {
    return kirx::rt::math_abs(a);
}

extern "C" std::int32_t kirx_native_math_min_i32(std::int32_t a, std::int32_t b) {
    return kirx::rt::math_min(a, b);
}

extern "C" std::int64_t kirx_native_math_min_i64(std::int64_t a, std::int64_t b) {
    return kirx::rt::math_min(a, b);
}

extern "C" double kirx_native_math_min_double(double a, double b) {
    return kirx::rt::math_min(a, b);
}

extern "C" std::int32_t kirx_native_math_max_i32(std::int32_t a, std::int32_t b) {
    return kirx::rt::math_max(a, b);
}

extern "C" std::int64_t kirx_native_math_max_i64(std::int64_t a, std::int64_t b) {
    return kirx::rt::math_max(a, b);
}

extern "C" double kirx_native_math_max_double(double a, double b) {
    return kirx::rt::math_max(a, b);
}

extern "C" double kirx_native_math_pi_double() {
    return kirx::rt::math_pi();
}

#if defined(KIRX_LLVM_FILES) || defined(KIRX_LLVM_JSON) || defined(KIRX_LLVM_PROCESS)
#include "kirx/stdlib.hpp"

// Result uses the same tag and immutable payload storage as KIR enum constructors.
namespace {
template <class T>
void put_payload(ListStorage** out, T value) {
    static_assert(std::is_trivially_copyable_v<T>);
    std::memcpy(kirx_list_push(out, sizeof(T), 0), &value, sizeof(T));
}

template <class T>
auto handle(const T& value) {
    if constexpr (std::is_same_v<T, Text>) {
        return keep(value);
    } else if constexpr (std::is_same_v<T, bool>) {
        return static_cast<std::uint8_t>(value);
    } else {
        return export_list(value);
    }
}

template <class T>
int send_result(ListStorage** out, std::expected<T, Text> result) {
    if (!result) {
        put_payload(out, keep(result.error()));
        return 1;
    }
    if constexpr (!std::is_void_v<T>) {
        put_payload(out, handle(*result));
    }
    return 0;
}
} // namespace
#endif

#ifdef KIRX_LLVM_FILES
#include "kirx/fs.hpp"

extern "C" int kirx_native_io_read_file(const Text* path, ListStorage** out) {
    return send_result(out, kirx::rt::io_read_file(string_value(path)));
}

extern "C" int kirx_native_io_write_file(const Text* path, const Text* value, ListStorage** out) {
    return send_result(out, kirx::rt::io_write_file(string_value(path), string_value(value)));
}

extern "C" int kirx_native_io_append_file(const Text* path, const Text* value, ListStorage** out) {
    return send_result(out, kirx::rt::io_append_file(string_value(path), string_value(value)));
}

extern "C" int kirx_native_io_read_bytes(const Text* path, ListStorage** out) {
    return send_result(out, kirx::rt::io_read_bytes(string_value(path)));
}

extern "C" int kirx_native_io_write_bytes(const Text* path, ListStorage* bytes, ListStorage** out) {
    return send_result(
        out, kirx::rt::io_write_bytes(string_value(path), import_list<std::uint8_t>(bytes)));
}

extern "C" int kirx_native_io_file_exists(const Text* path) {
    return kirx::rt::io_file_exists(string_value(path));
}

extern "C" int kirx_native_io_read_line(const Text** out) {
    auto line = kirx::rt::io_read_line();
    if (!line) {
        return 0;
    }
    *out = keep(*line);
    return 1;
}

extern "C" void kirx_native_io_eprintln(const Text* text) {
    kirx::rt::io_eprintln(string_value(text));
}

extern "C" double kirx_native_time_monotonic() {
    return kirx::rt::time_monotonic();
}

extern "C" std::int64_t kirx_native_time_millis() {
    return kirx::rt::time_millis();
}

extern "C" void kirx_native_time_sleep(double seconds) {
    kirx::rt::time_sleep(seconds);
}

extern "C" int kirx_native_fs_join(const Text* path, const Text* name, ListStorage** out) {
    return send_result(out, kirx::rt::fs_join(string_value(path), string_value(name)));
}

extern "C" int kirx_native_fs_parent(const Text* path, ListStorage** out) {
    return send_result(out, kirx::rt::fs_parent(string_value(path)));
}

extern "C" int kirx_native_fs_filename(const Text* path, ListStorage** out) {
    return send_result(out, kirx::rt::fs_filename(string_value(path)));
}

extern "C" int kirx_native_fs_kind(const Text* path, ListStorage** out) {
    return send_result(out, kirx::rt::fs_kind(string_value(path)));
}

extern "C" int kirx_native_fs_create_directories(const Text* path, ListStorage** out) {
    return send_result(out, kirx::rt::fs_create_directories(string_value(path)));
}

extern "C" int kirx_native_fs_list_dir(const Text* path, ListStorage** out) {
    return send_result(out, kirx::rt::fs_list_dir(string_value(path)));
}
#endif

#ifdef KIRX_LLVM_PROCESS
#include "kirx/process.hpp"

extern "C" int kirx_native_process_run(const Text* program, ListStorage* args, int present,
                                       const Text* cwd, ListStorage** out) {
    auto result =
        kirx::rt::process_run(string_value(program), import_list<Text>(args),
                              present ? std::optional<Text>{string_value(cwd)} : std::nullopt);
    if (!result) {
        put_payload(out, keep(result.error()));
        return 1;
    }

    // Keep field order identical to the LLVM tuple { i64, ptr, ptr }.
    struct Output {
        std::int64_t status;
        ListStorage* output;
        ListStorage* error;
    };

    auto& [status, output, error] = *result;
    put_payload(out, Output{status, export_list(output), export_list(error)});
    return 0;
}
#endif

#ifdef KIRX_LLVM_JSON
#include "kirx/json.hpp"

namespace {
using Json = kirx::rt::Json;

const Json& json_value(const Json* p) {
    static const Json null;
    return p ? *p : null;
}

const Json* json_handle(Json value) {
    if (!value.node) {
        return nullptr;
    }
    static std::vector<std::unique_ptr<Json>> documents;
    std::lock_guard guard(arena_lock);
    return documents.emplace_back(std::make_unique<Json>(std::move(value))).get();
}

int json_result(ListStorage** out, std::expected<Json, Text> result) {
    if (!result) {
        put_payload(out, keep(result.error()));
        return 1;
    }
    put_payload(out, json_handle(std::move(*result)));
    return 0;
}

template <class T, class U>
int optional_scalar(std::optional<T> result, U* out) {
    if (!result) {
        return 0;
    }
    *out = static_cast<U>(*result);
    return 1;
}
} // namespace

extern "C" int kirx_native_json_parse(const Text* s, ListStorage** out) {
    return json_result(out, kirx::rt::json_parse(string_value(s)));
}

extern "C" const Text* kirx_native_json_stringify(const Json* v) {
    return keep(kirx::rt::json_stringify(json_value(v)));
}

extern "C" const Text* kirx_native_json_kind(const Json* v) {
    return keep(kirx::rt::json_kind(json_value(v)));
}

extern "C" const Json* kirx_native_json_null() {
    return nullptr;
}

extern "C" const Json* kirx_native_json_boolean(int v) {
    return json_handle(kirx::rt::json_boolean(v != 0));
}

extern "C" const Json* kirx_native_json_integer(std::int64_t v) {
    return json_handle(kirx::rt::json_integer(v));
}

extern "C" const Json* kirx_native_json_unsigned(std::uint64_t v) {
    return json_handle(kirx::rt::json_unsigned(v));
}

extern "C" int kirx_native_json_number(double v, ListStorage** out) {
    return json_result(out, kirx::rt::json_number(v));
}

extern "C" int kirx_native_json_text(const Text* s, ListStorage** out) {
    return json_result(out, kirx::rt::json_text(string_value(s)));
}

extern "C" const Json* kirx_native_json_object() {
    return json_handle(kirx::rt::json_object());
}

extern "C" int kirx_native_json_array(ListStorage* input, ListStorage** out) {
    kirx::rt::List<Json> items;
    for (auto* value : import_list<const Json*>(input)) {
        items.push(json_value(value));
    }
    return json_result(out, kirx::rt::json_array(items));
}

extern "C" int kirx_native_json_as_array(const Json* v, ListStorage** out) {
    auto items = kirx::rt::json_as_array(json_value(v));
    if (!items) {
        return 0;
    }
    for (auto& item : *items) {
        put_payload(out, json_handle(item));
    }
    return 1;
}

extern "C" int kirx_native_json_keys(const Json* v, ListStorage** out) {
    auto keys = kirx::rt::json_keys(json_value(v));
    if (!keys) {
        return 0;
    }
    *out = export_list(*keys);
    return 1;
}

extern "C" int kirx_native_json_as_string(const Json* v, const Text** out) {
    auto result = kirx::rt::json_as_string(json_value(v));
    if (!result) {
        return 0;
    }
    *out = keep(*result);
    return 1;
}

extern "C" int kirx_native_json_get(const Json* v, const Text* key, const Json** out) {
    auto result = kirx::rt::json_get(json_value(v), string_value(key));
    if (!result) {
        return 0;
    }
    *out = json_handle(*result);
    return 1;
}

extern "C" int kirx_native_json_set(const Json* v, const Text* key, const Json* item,
                                    ListStorage** out) {
    return json_result(out, kirx::rt::json_set(json_value(v), string_value(key), json_value(item)));
}

extern "C" int kirx_native_json_as_bool(const Json* v, std::uint8_t* out) {
    return optional_scalar(kirx::rt::json_as_bool(json_value(v)), out);
}

extern "C" int kirx_native_json_as_i64(const Json* v, std::int64_t* out) {
    return optional_scalar(kirx::rt::json_as_i64(json_value(v)), out);
}

extern "C" int kirx_native_json_as_u64(const Json* v, std::uint64_t* out) {
    return optional_scalar(kirx::rt::json_as_u64(json_value(v)), out);
}

extern "C" int kirx_native_json_as_f64(const Json* v, double* out) {
    return optional_scalar(kirx::rt::json_as_f64(json_value(v)), out);
}
#endif

#ifdef KIRX_LLVM_THREADS
#include "kirx/thread.hpp"

#include <utility>

namespace {
using Lock = kirx::rt::Mutex<Slot>;
using Pipe = kirx::rt::Channel<Slot>;
using Task = kirx::rt::ThreadHandle<Slot>;
using Scope = kirx::rt::ThreadScope;

// Owned by the C++ coroutine, never by a worker thread. The LLVM frame yields
// a task to await and consumes the value only after the driver resumes it.
struct AwaitPoint {
    Task* waiting = nullptr;
    void* frame = nullptr;
    Slot value;
};

using AsyncBody = void (*)(void*, AwaitPoint*, void*);
using Resume = void (*)(void*);

// A handle can be copied into an aggregate or retained by a closure.
template <class T>
T* retain_handle(T value) {
    static std::vector<std::unique_ptr<T>> handles;
    std::lock_guard guard(arena_lock);
    return handles.emplace_back(std::make_unique<T>(std::move(value))).get();
}

Slot copy_slot(const void* value, std::uint64_t size) {
    Slot slot(std::max<std::uint64_t>(1, (size + 7) / 8));
    std::memcpy(slot.data(), value, size);
    return slot;
}

// The caller may drop a closure before its worker or continuation runs.
std::shared_ptr<void> keep_environment(void* env) {
    if (!env) {
        return {};
    }
    kirx_retain(env);
    return {env, kirx_release};
}

struct Callback {
    Transform apply;
    void* fn;
    std::shared_ptr<void> env;
    std::uint64_t bytes;

    Slot operator()(Slot input) const {
        Slot output(std::max<std::uint64_t>(1, (bytes + 7) / 8));
        ++scope_depth;
        apply(fn, env.get(), input.data(), output.data());
        --scope_depth;
        return output;
    }
};
} // namespace

extern "C" Lock* kirx_mutex_new(const void* value, std::uint64_t bytes) {
    return retain_handle(Lock(copy_slot(value, bytes)));
}

extern "C" void kirx_mutex_get(Lock* lock, void* out, std::uint64_t bytes) {
    auto value = lock->get();
    std::memcpy(out, value.data(), bytes);
}

extern "C" void kirx_mutex_set(Lock* lock, const void* value, std::uint64_t bytes) {
    lock->set(copy_slot(value, bytes));
}

extern "C" void kirx_mutex_update(Lock* lock, Transform apply, void* fn, void* env,
                                  std::uint64_t bytes) {
    lock->update(Callback{apply, fn, keep_environment(env), bytes});
}

extern "C" Pipe* kirx_channel_new() {
    return retain_handle(Pipe(Pipe::Make{}));
}

extern "C" void kirx_channel_send(Pipe* pipe, const void* value, std::uint64_t bytes) {
    pipe->send(copy_slot(value, bytes));
}

extern "C" int kirx_channel_receive(Pipe* pipe, void* out, std::uint64_t bytes) {
    auto item = pipe->receive();
    if (!item) {
        return 0;
    }
    std::memcpy(out, item->data(), bytes);
    return 1;
}

extern "C" void kirx_channel_close(Pipe* pipe) {
    pipe->close();
}

extern "C" Scope* kirx_scope_begin() {
    ++scope_depth;
    return retain_handle(Scope(Scope::Make{}));
}

extern "C" void kirx_scope_end(Scope* scope) {
    scope->finish();
    --scope_depth;
}

extern "C" Task* kirx_spawn(Scope* scope, Transform apply, void* fn, void* env,
                            std::uint64_t bytes) {
    Callback callback{apply, fn, keep_environment(env), bytes};
    return retain_handle(scope->spawn([callback] { return callback({}); }));
}

extern "C" void kirx_await(AwaitPoint* point, void* frame, Task* task) {
    point->frame = frame;
    point->waiting = task;
}

extern "C" void* kirx_await_value(AwaitPoint* point) {
    return point->value.data();
}

extern "C" Task* kirx_async(Scope* scope, AsyncBody start, void* env, Resume resume,
                            std::uint64_t bytes) {
    auto closure = keep_environment(env);
    return retain_handle(scope->async([=]() -> kirx::rt::AsyncTask<Slot> {
        AwaitPoint point;
        Slot output(std::max<std::uint64_t>(1, (bytes + 7) / 8));
        ++scope_depth;
        start(closure.get(), &point, output.data());
        --scope_depth;
        // Subscribe only after the LLVM frame has suspended. A task which
        // completes immediately can then resume it without racing the yield.
        while (auto* task = std::exchange(point.waiting, nullptr)) {
            point.value = co_await task->suspend();
            ++scope_depth;
            resume(point.frame);
            --scope_depth;
        }
        co_return output;
    }));
}

extern "C" Task* kirx_then(Task* task, Transform apply, void* fn, void* env, std::uint64_t bytes) {
    return retain_handle(task->then(Callback{apply, fn, keep_environment(env), bytes}));
}

extern "C" int kirx_ready(Task* task) {
    return task->ready();
}

extern "C" void kirx_join(Task* task, void* out, std::uint64_t bytes) {
    auto value = task->join();
    if (bytes) {
        std::memcpy(out, value.data(), bytes);
    }
}
#endif

#ifdef KIRX_LLVM_FILES
extern "C" void kirx_native_test_assert(int condition, const char* path, int line) {
    if (!condition) {
        kirx::rt::panic_at(KIRX_MSG("assert が失敗した", "assertion failed"), path, line);
    }
}

extern "C" void kirx_native_test_fail(const Text* message, const char* path, int line) {
    kirx::rt::panic_at(string_value(message).view(), path, line);
}

namespace {
template <class T>
void check_equal(bool expected, const T& a, const T& b, const char* path, int line) {
    if ((a == b) != expected) {
        auto reason =
            expected
                ? KIRX_MSG("assert_eq が失敗した（等しくない）", "assert_eq failed (not equal)")
                : KIRX_MSG("assert_ne が失敗した（等しい）", "assert_ne failed (equal)");
        kirx::rt::panic_at(kirx::rt::stdlib_detail::comparison_message(reason, a, b), path, line);
    }
}
} // namespace

extern "C" void kirx_native_test_assert_eq_bool(int a, int b, const char* path, int line) {
    check_equal(true, bool(a), bool(b), path, line);
}

extern "C" void kirx_native_test_assert_ne_bool(int a, int b, const char* path, int line) {
    check_equal(false, bool(a), bool(b), path, line);
}

extern "C" void kirx_native_test_assert_eq_i32(std::int32_t a, std::int32_t b, const char* path,
                                               int line) {
    check_equal(true, a, b, path, line);
}

extern "C" void kirx_native_test_assert_ne_i32(std::int32_t a, std::int32_t b, const char* path,
                                               int line) {
    check_equal(false, a, b, path, line);
}

extern "C" void kirx_native_test_assert_eq_i64(std::int64_t a, std::int64_t b, const char* path,
                                               int line) {
    check_equal(true, a, b, path, line);
}

extern "C" void kirx_native_test_assert_ne_i64(std::int64_t a, std::int64_t b, const char* path,
                                               int line) {
    check_equal(false, a, b, path, line);
}

extern "C" void kirx_native_test_assert_eq_double(double a, double b, const char* path, int line) {
    check_equal(true, a, b, path, line);
}

extern "C" void kirx_native_test_assert_ne_double(double a, double b, const char* path, int line) {
    check_equal(false, a, b, path, line);
}

extern "C" void kirx_native_test_assert_eq_char(std::uint32_t a, std::uint32_t b, const char* path,
                                                int line) {
    check_equal(true, char32_t(a), char32_t(b), path, line);
}

extern "C" void kirx_native_test_assert_ne_char(std::uint32_t a, std::uint32_t b, const char* path,
                                                int line) {
    check_equal(false, char32_t(a), char32_t(b), path, line);
}

extern "C" void kirx_native_test_assert_eq_ptr(const Text* a, const Text* b, const char* path,
                                               int line) {
    check_equal(true, string_value(a), string_value(b), path, line);
}

extern "C" void kirx_native_test_assert_ne_ptr(const Text* a, const Text* b, const char* path,
                                               int line) {
    check_equal(false, string_value(a), string_value(b), path, line);
}
#endif
