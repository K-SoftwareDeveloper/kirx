#include "codegen/llvm.hpp"

#include "kir/kir.hpp"
#include "sema/sema.hpp"
#include "source/source_manager.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <format>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace kirx::codegen {
namespace {
using namespace kir;

struct Emitter {
    Emitter(const source::SourceManager& manager, ClangVersion version, std::string* error)
        : sources(manager), clang_major(version), reason(error) {}

    const source::SourceManager& sources;
    std::string globals;
    std::set<std::string> declarations;
    bool runtime = false;
    bool files = false;
    bool json = false;
    bool process = false;
    bool threads = false;
    ClangVersion clang_major;
    std::string* reason;
    bool coroutine = false;
    std::string coro_end;
    std::string void_return;

    std::unordered_map<const sema::Struct*, const Struct*> records;

    // One runtime tag per instantiated type, not per generic declaration.
    std::vector<Type> concrete;
    std::vector<const Function*> dispatch_slots;
    std::set<const sema::Enum*> simple;

    bool plain(Type t) const { return t.is_enum() && simple.contains(t.as_enum()); }

    std::vector<Type> expanding;

    using Bindings = std::vector<std::pair<Type, Type>>;
    Bindings bindings;

    struct Job {
        std::string name;
        const Function* fn;
        const LambdaExpr* lambda;
        Bindings types;
        const Struct* owner;
        bool async = false;
    };

    std::vector<Job> jobs;
    std::set<const Function*> queued;
    const Struct* owner = nullptr;
    std::string self;

    // Own the composite types created while specializing KIR declarations.
    sema::Analysis specialization_types;

    Type resolve(Type t) const {
        for (auto [param, actual] : bindings) {
            t = specialization_types.substitute(t, {&param, 1}, {&actual, 1});
        }
        return t;
    }

    std::string ffi_unsupported(std::string message) const {
        if (reason && reason->empty()) {
            *reason = std::move(message);
        }
        return {};
    }

    std::string ir_type(Type type, bool layout = false) {
        type = resolve(type);
        if (type.is_struct() && extern_records.contains(type.as_struct())) {
            return native_layout(*extern_records.at(type.as_struct()));
        }
        if (type.is_sync() || type.kind() == TypeKind::ThreadHandle ||
            type.kind() == TypeKind::ThreadScope) {
            return "ptr";
        }
        if (type.kind() == TypeKind::Json) {
            return "ptr";
        }
        if (type.is_function()) {
            return "{ ptr, ptr }";
        }
        if (type.is_class() && !layout) {
            return records.contains(type.as_struct()) ? "ptr" : "";
        }

        if (plain(type)) {
            return "i32";
        }
        if (type.is_enum() || type.is_result()) {
            return "{ i32, ptr }";
        }
        if (type.is_optional()) {
            auto inner = ir_type(type.element());
            return inner.empty() ? std::string{} : "{ i1, " + inner + " }";
        }
        if (type.is_map() && ir_type(type.element()).empty()) {
            return {};
        }
        if (type.is_set() || type.is_map()) {
            auto item = type.is_map() ? type.key() : type.element();
            return plain(item) || item.is_integer() || item.is_string() || item.is_bool() ||
                           item.is_char()
                       ? "ptr"
                       : "";
        }
        if (type.is_list()) {
            return ir_type(type.element()).empty() ? std::string{} : "ptr";
        }
        if (type.is_char()) {
            return "i32";
        }
        if (type.is_pointer() || type.is_c_function() || type.is_string()) {
            return "ptr";
        }
        if (type.is_array()) {
            auto item = ir_type(type.element());
            if (type.element().is_map() || type.element().is_set() || type.element().is_list() ||
                item.empty()) {
                return {};
            }
            return std::format("[{} x {}]", type.array_size(), item);
        }
        if (type.is_tuple() || type.is_struct() || type.is_class()) {
            std::string fields;
            auto append = [&](Type field) {
                auto item = ir_type(field);
                if (item.empty()) {
                    return false;
                }
                if (!fields.empty()) {
                    fields += ", ";
                }
                fields += item;
                return true;
            };
            if (type.is_tuple()) {
                for (auto item : type.elements()) {
                    if (!append(item)) {
                        return {};
                    }
                }
            } else {
                auto it = records.find(type.as_struct());
                if (it == records.end()) {
                    return {};
                }
                if (std::ranges::find(expanding, type) != expanding.end()) {
                    return {};
                }
                expanding.push_back(type);
                if (auto* base = it->second->base()) {
                    fields = ir_type(base->type(), true);
                    if (fields.empty()) {
                        expanding.pop_back();
                        return {};
                    }
                }
                for (auto* field : it->second->fields()) {
                    if (!append(specialization_types.member_type(field->type(), type))) {
                        expanding.pop_back();
                        return {};
                    }
                }
                if (type.is_struct() && has_destructor(*it->second)) {
                    fields += fields.empty() ? "i1" : ", i1";
                }
                expanding.pop_back();
            }
            return "{ " + fields + " }";
        }
        switch (type.kind()) {
            case TypeKind::Bool:
                return "i1";
            case TypeKind::F32:
                return "float";
            case TypeKind::F64:
                return "double";
            case TypeKind::I8:
            case TypeKind::U8:
                return "i8";
            case TypeKind::I16:
            case TypeKind::U16:
                return "i16";
            case TypeKind::I32:
            case TypeKind::U32:
                return "i32";
            case TypeKind::ISize:
            case TypeKind::USize:
            case TypeKind::I64:
            case TypeKind::U64:
                return "i64";
            default:
                return {};
        }
    }

    // Escape every byte, including quotes, backslashes and UTF-8 multibyte units.
    std::string literal(std::string_view bytes) {
        const auto name = std::format("@str{}", next++);
        globals += std::format("{} = private constant [{} x i8] c\"", name, bytes.size() + 1);
        for (const char ch : bytes) {
            globals += std::format("\\{:02X}", static_cast<unsigned char>(ch));
        }
        globals += "\\00\"\n";
        return name;
    }

    bool indirect_strings = false;
    std::size_t string_operations = 0;

    std::string string_literal(std::string_view bytes) {
        if (bytes.empty()) {
            return "null";
        }
        runtime = true;
        ++string_operations;
        declarations.insert("declare ptr @kirx_text(ptr, i64)\n");
        return instruction(
            std::format("call ptr @kirx_text(ptr {}, i64 {})", literal(bytes), bytes.size()));
    }

    std::string concat(const std::string& a, const std::string& b) {
        if (a == "null") {
            return b;
        }
        if (b == "null") {
            return a;
        }
        runtime = true;
        ++string_operations;
        declarations.insert("declare ptr @kirx_concat(ptr, ptr)\n");
        return instruction("call ptr @kirx_concat(ptr " + a + ", ptr " + b + ")");
    }

    std::string format_value(Type type, std::string value, std::string spec) {
        auto abi = ir_type(type);
        std::string fn;
        if (type.is_string()) {
            if (spec.empty()) {
                return value;
            }
            fn = "text";
        } else if (type.is_char()) {
            fn = "char";
        } else if (type.is_bool()) {
            fn = "bool";
            abi = "i32";
            value = instruction("zext i1 " + value + " to i32");
        } else if (type.is_integer()) {
            fn = type.is_signed_integer() ? "signed" : "unsigned";
            abi = "i64";
            value = offset64(type, value);
        } else if (type.is_float()) {
            fn = abi == "float" ? "f32" : "f64";
            if (spec.contains('.') && !std::string_view{"feEgG"}.contains(spec.back())) {
                spec += 'f';
            }
        } else {
            return {};
        }
        runtime = true;
        ++string_operations;
        declarations.insert("declare ptr @kirx_fmt_" + fn + "(" + abi + ", ptr)\n");
        auto pattern = literal(spec.empty() ? "" : "{:" + spec + "}");
        return instruction(
            std::format("call ptr @kirx_fmt_{}({} {}, ptr {})", fn, abi, value, pattern));
    }

    std::string interpolate(const InterpolateExpr& expr) {
        auto result = string_literal(expr.texts().front());
        std::size_t i = 1;
        for (auto part : expr.values()) {
            auto value = expression(*part.value);
            if (value.empty()) {
                return {};
            }
            auto item = format_value(part.value->type(), value, std::string{part.spec});
            if (item.empty()) {
                return {};
            }
            result = concat(result, item);
            result = concat(result, string_literal(expr.texts()[i++]));
        }
        return result;
    }

    bool print(const BuiltinCallExpr& call) {
        if ((call.builtin() != Builtin::Print && call.builtin() != Builtin::Println) ||
            call.args().size() != 1) {
            return false;
        }
        const auto& arg = *call.args().front();
        const auto formatted = [&](std::string_view fmt, const std::string& value) {
            text += std::format("  call i32 (ptr, ...) @printf(ptr {}, {})\n", literal(fmt), value);
        };
        if (arg.kind() == ExprKind::StringConst) {
            auto bytes = cast<StringConstExpr>(&arg)->value();
            while (!bytes.empty()) {
                const auto end = bytes.find('\0');
                if (end != 0) {
                    formatted("%s", "ptr " + literal(bytes.substr(0, end)));
                }
                if (end == std::string_view::npos) {
                    break;
                }
                text += "  call i32 @putchar(i32 0)\n";
                bytes.remove_prefix(end + 1);
            }
        } else {
            const auto value = expression(arg);
            if (value.empty()) {
                return false;
            }
            const auto type = ir_type(arg.type());
            if (arg.type().is_string() || arg.type().is_char()) {
                runtime = true;
                declarations.insert("declare void @kirx_print_text(ptr)\n");
                auto handle = format_value(arg.type(), value, {});
                text += "  call void @kirx_print_text(ptr " + handle + ")\n";
            } else if (arg.type().is_float()) {
                runtime = true;
                const auto fn = type == "float" ? "@kirx_print_f32" : "@kirx_print_f64";
                declarations.insert(std::format("declare void {}({})\n", fn, type));
                text += std::format("  call void {}({} {})\n", fn, type, value);
            } else if (type == "i1") {
                const auto yes = literal("true");
                const auto no = literal("false");
                formatted("%s", "ptr " + instruction(std::format("select i1 {}, ptr {}, ptr {}",
                                                                 value, yes, no)));
            } else {
                if (!arg.type().is_integer()) {
                    return false;
                }
                const bool sign = arg.type().is_signed_integer();
                if (arg.type().bit_width() < 32) {
                    const auto widened = instruction(
                        std::format("{} {} {} to i32", sign ? "sext" : "zext", type, value));
                    formatted(sign ? "%d" : "%u", "i32 " + widened);
                } else {
                    formatted(type == "i64" ? (sign ? "%lld" : "%llu") : (sign ? "%d" : "%u"),
                              type + " " + value);
                }
            }
        }
        if (call.builtin() == Builtin::Println) {
            text += "  call i32 @putchar(i32 10)\n";
        }
        return true;
    }

    std::string text;
    std::unordered_map<const Function*, std::string> names;
    std::unordered_map<const Local*, std::string> locals;
    std::size_t next = 0;
    std::string allocations;
    bool terminated = false;

    // Allocate once per invocation, even for locals declared inside loops.
    void allocate(const Local& local) {
        if (locals.contains(&local)) {
            return; // A defer body may be emitted at several exits.
        }
        const auto slot = std::format("%slot{}", locals.size());
        allocations += "  " + slot + " = alloca " + ir_type(local.type()) + "\n";
        // A branch may skip the declaration, but its slot can still appear in a loop root set.
        if (local.type().is_string()) {
            allocations += "  store ptr null, ptr " + slot + "\n";
        }
        locals.emplace(&local, slot);
    }

    void store(const Local& local, const std::string& value) {
        text +=
            std::format("  store {} {}, ptr {}\n", ir_type(local.type()), value, locals.at(&local));
    }

    std::string instruction(const std::string& rhs) {
        const auto id = std::format("%v{}", next++);
        text += std::format("  {} = {}\n", id, rhs);
        return id;
    }

    std::string convert(const ConvertExpr& e) {
        const auto from = e.operand()->type();
        const auto to = e.type();
        const auto src = ir_type(from);
        const auto dst = ir_type(to);
        if ((from.is_class() && to.is_class() && src == "ptr" && dst == "ptr") ||
            (from.is_pointer() && to.is_pointer())) {
            return expression(*e.operand());
        }
        if (from.is_char() && to.is_integer()) {
            auto value = expression(*e.operand());
            if (value.empty() || dst == "i32") {
                return value;
            }
            return instruction(
                std::format("{} i32 {} to {}", to.bit_width() < 32 ? "trunc" : "zext", value, dst));
        }
        if (from.is_integer() && to.is_char()) {
            auto value = expression(*e.operand());
            if (value.empty()) {
                return {};
            }
            runtime = true;
            declarations.insert("declare i32 @kirx_char(i64, ptr, i32)\n");
            return instruction(std::format("call i32 @kirx_char(i64 {}, {})", offset64(from, value),
                                           location(e.span())));
        }
        if (src.empty() || !from.is_numeric() || !to.is_numeric()) {
            return {};
        }
        const auto value = expression(*e.operand());
        if (src == dst || value.empty()) {
            return value;
        }
        std::string opcode;
        if (from.is_float() && to.is_integer()) {
            // Release conversions saturate at both bounds and map NaN to zero.
            const auto fn =
                std::format("@llvm.fpto{}i.sat.{}.{}", to.is_signed_integer() ? "s" : "u", dst,
                            src == "float" ? "f32" : "f64");
            declarations.insert(std::format("declare {} {}({})\n", dst, fn, src));
            return instruction(std::format("call {} {}({} {})", dst, fn, src, value));
        }
        if (from.is_float()) {
            opcode = src == "float" ? "fpext" : "fptrunc";
        } else if (to.is_float()) {
            opcode = from.is_signed_integer() ? "sitofp" : "uitofp";
        } else if (from.bit_width() > to.bit_width()) {
            opcode = "trunc";
        } else {
            opcode = from.is_signed_integer() ? "sext" : "zext";
        }
        return instruction(std::format("{} {} {} to {}", opcode, src, value, dst));
    }

    std::string divide(source::Span span, Type operand, const std::string& lhs,
                       const std::string& rhs, bool remainder) {
        const auto type = ir_type(operand);
        const auto zero = instruction(std::format("icmp eq {} {}, 0", type, rhs));
        const auto id = std::to_string(next++);
        text += std::format("  br i1 {}, label %zero{}, label %divide{}\n", zero, id, id);
        label("zero" + id);
        runtime = true;
        declarations.insert("declare void @kirx_div_zero(i32, ptr, i32) noreturn\n");
        const auto& file = sources.file(span.file);
        text +=
            std::format("  call void @kirx_div_zero(i32 {}, ptr {}, i32 {})\n  unreachable\n",
                        remainder ? 1 : 0, literal(file.path()), file.line_column(span.begin).line);
        label("divide" + id);
        if (!operand.is_signed_integer()) {
            return instruction(
                std::format("{} {} {}, {}", remainder ? "urem" : "udiv", type, lhs, rhs));
        }
        // LLVM sdiv and srem are undefined for MIN/-1. Division by +1
        // followed by wrapping negation also handles the minimum value.
        const auto minus = instruction(std::format("icmp eq {} {}, -1", type, rhs));
        const auto safe =
            instruction(std::format("select i1 {}, {} 1, {} {}", minus, type, type, rhs));
        const auto result =
            instruction(std::format("{} {} {}, {}", remainder ? "srem" : "sdiv", type, lhs, safe));
        if (remainder) {
            return result;
        }
        const auto neg = instruction(std::format("sub {} 0, {}", type, lhs));
        return instruction(
            std::format("select i1 {}, {} {}, {} {}", minus, type, neg, type, result));
    }

    struct StaticSlot {
        const Field* field;
        Type receiver;
        std::string symbol;
    };

    std::vector<StaticSlot> statics;

    std::string static_field(const Field& field, Type receiver) {
        receiver = resolve(receiver);
        // Type equality is identity-based. Re-intern source and specialized types
        // in the same arena so Box<int>.count aliases count inside Box<T>.
        receiver =
            specialization_types.substitute(receiver, field.owner().type_params(), receiver.args());
        for (const auto& slot : statics) {
            if (slot.field == &field && slot.receiver == receiver) {
                return slot.symbol;
            }
        }
        auto type = specialization_types.member_type(field.type(), receiver);
        if (!type.is_numeric() && !type.is_bool()) {
            return {};
        }
        std::string value = "zeroinitializer";
        if (auto* init = field.default_value()) {
            if (init->kind() != ExprKind::IntConst && init->kind() != ExprKind::BoolConst &&
                init->kind() != ExprKind::FloatConst) {
                return {};
            }
            value = expression(*init);
            if (value.empty()) {
                return {};
            }
        }
        auto name = std::format("@static{}", statics.size());
        statics.push_back({&field, receiver, name});
        globals += std::format("{} = internal global {} {}\n", name, ir_type(type), value);
        return name;
    }

    std::string offset64(Type type, const std::string& value) {
        if (type.bit_width() == 64) {
            return value;
        }
        return instruction(std::format(
            "{} {} {} to i64", type.is_signed_integer() ? "sext" : "zext", ir_type(type), value));
    }

    std::string location(source::Span span) {
        const auto& file = sources.file(span.file);
        return std::format("ptr {}, i32 {}", literal(file.path()),
                           file.line_column(span.begin).line);
    }

    std::string size_of(Type type) {
        return "i64 ptrtoint (ptr getelementptr (" + ir_type(type) + ", ptr null, i32 1) to i64)";
    }

    std::string scratch(const std::string& type) {
        auto slot = std::format("%tmp{}", next++);
        allocations += "  " + slot + " = alloca " + type + "\n";
        return slot;
    }

    void list_push(const std::string& slot, Type item, const std::string& value) {
        runtime = true;
        declarations.insert("declare ptr @kirx_list_push(ptr, i64, i32)\n");
        auto dest = instruction(std::format("call ptr @kirx_list_push(ptr {}, {}, i32 {})", slot,
                                            size_of(item), collection(item) ? 1 : 0));
        write_value(ir_type(item), dest, value);
    }

    int key_tag(Type item) {
        // Mirror the key tag used by key_order in llvm_support.cpp.
        int tag = item.is_string()                  ? 0
                  : item.is_bool()                  ? 1
                  : (item.is_char() || plain(item)) ? 4
                                                    : static_cast<int>(item.bit_width() / 8);
        if (item.is_signed_integer()) {
            tag = -tag;
        }
        return tag;
    }

    enum class MapAccess { Lookup, Read, Write, Upsert, Remove };

    std::string map_access(Type map, const std::string& slot, const std::string& value,
                           MapAccess op, source::Span span) {
        if (slot.empty() || value.empty() || ir_type(map).empty()) {
            return {};
        }
        runtime = true;
        auto key = scratch(ir_type(map.key()));
        write_value(ir_type(map.key()), key, value);
        auto item = map.element();
        bool nested = item.is_list() || item.is_set() || item.is_map();
        declarations.insert(
            "declare ptr @kirx_map_access(ptr, ptr, i32, i32, i64, i32, ptr, i32, ptr)\n");
        auto drop = op == MapAccess::Remove && managed(item) ? visitor(item, Action::Drop) : "null";
        return instruction(std::format(
            "call ptr @kirx_map_access(ptr {}, ptr {}, i32 {}, i32 {}, {}, i32 {}, {}, ptr {})",
            slot, key, key_tag(map.key()), static_cast<int>(op), size_of(item), nested ? 1 : 0,
            location(span), drop));
    }

    std::string map_literal(const ListLiteralExpr& list) {
        auto slot = scratch("ptr");
        write_value("ptr", slot, "null");
        auto entries = list.elements();
        for (std::size_t i = 0; i < entries.size(); i += 2) {
            auto key = expression(*entries[i]);
            auto value = own(*entries[i + 1]);
            auto dest = map_access(list.type(), slot, key, MapAccess::Upsert, list.span());
            if (value.empty() || dest.empty()) {
                return {};
            }
            visit(list.type().element(), dest, Action::Drop);
            write_value(ir_type(list.type().element()), dest, value);
        }
        return instruction("load ptr, ptr " + slot);
    }

    std::string map_builtin(const BuiltinCallExpr& call) {
        auto args = call.args();
        auto map = args.front()->type();
        if (ir_type(map).empty()) {
            return {};
        }
        auto op = call.builtin();
        // The RHS of m[k] = v runs before the receiver and key.
        std::string assigned;
        if (op == Builtin::MapSet) {
            assigned = own(*args[2]);
            if (assigned.empty()) {
                return {};
            }
        }
        auto slot = address(*args.front(), true);
        if (slot.empty()) {
            return {};
        }
        runtime = true;
        if (op == Builtin::MapClear) {
            visit(map, slot, Action::Drop);
            write_value("ptr", slot, "null");
            return "void";
        }
        if (op == Builtin::MapLen) {
            return list_length(instruction("load ptr, ptr " + slot));
        }
        if (op == Builtin::MapKeys || op == Builtin::MapValues) {
            declarations.insert("declare ptr @kirx_map_snapshot(ptr, i32)\n");
            auto handle = instruction("load ptr, ptr " + slot);
            return instruction(std::format("call ptr @kirx_map_snapshot(ptr {}, i32 {})", handle,
                                           op == Builtin::MapKeys ? 1 : 0));
        }
        if (op != Builtin::MapSet && op != Builtin::MapContains && op != Builtin::MapRemove &&
            op != Builtin::MapGet) {
            return {};
        }
        auto mode = op == Builtin::MapSet      ? MapAccess::Upsert
                    : op == Builtin::MapRemove ? MapAccess::Remove
                                               : MapAccess::Lookup;
        auto ptr = map_access(map, slot, expression(*args[1]), mode, call.span());
        if (ptr.empty()) {
            return {};
        }
        auto item = map.element();
        auto type = ir_type(item);
        if (op == Builtin::MapSet) {
            visit(item, ptr, Action::Drop);
            write_value(type, ptr, assigned);
            // The assignment expression also returns the stored value.
            if (item.is_list() || item.is_map() || item.is_set()) {
                declarations.insert("declare void @kirx_list_share(ptr)\n");
                text += "  call void @kirx_list_share(ptr " + assigned + ")\n";
            }
            return assigned;
        }
        auto found = instruction("icmp ne ptr " + ptr + ", null");
        if (op != Builtin::MapGet) {
            return found;
        }
        auto opt = ir_type(call.type());
        if (opt.empty()) {
            return {};
        }
        auto result = scratch(opt);
        auto id = std::to_string(next++);
        text += std::format("  br i1 {}, label %hit{}, label %miss{}\n", found, id, id);
        label("hit" + id);
        auto value = instruction("load " + type + ", ptr " + ptr);
        if (item.is_list() || item.is_map() || item.is_set()) {
            declarations.insert("declare void @kirx_list_share(ptr)\n");
            text += "  call void @kirx_list_share(ptr " + value + ")\n";
        }
        write_value(opt, result, wrap(call.type(), value));
        jump("lookup" + id);
        label("miss" + id);
        write_value(opt, result, "zeroinitializer");
        jump("lookup" + id);
        label("lookup" + id);
        return instruction("load " + opt + ", ptr " + result);
    }

    std::string set_operation(const std::string& slot, Type item, const std::string& value,
                              Builtin op) {
        runtime = true;
        declarations.insert("declare i32 @kirx_set_operation(ptr, ptr, i32, i32)\n");
        auto key = scratch(ir_type(item));
        write_value(ir_type(item), key, value);
        auto tag = key_tag(item);
        auto result = instruction(std::format(
            "call i32 @kirx_set_operation(ptr {}, ptr {}, i32 {}, i32 {})", slot, key, tag,
            op == Builtin::SetContains ? 0
            : op == Builtin::SetInsert ? 1
                                       : -1));
        return instruction("icmp ne i32 " + result + ", 0");
    }

    std::string list_literal(const ListLiteralExpr& list) {
        auto slot = scratch("ptr");
        write_value("ptr", slot, "null");
        for (auto* element : list.elements()) {
            auto value = own(*element);
            if (value.empty()) {
                return {};
            }
            if (list.type().is_set()) {
                set_operation(slot, list.type().element(), value, Builtin::SetInsert);
            } else {
                list_push(slot, list.type().element(), value);
            }
        }
        return instruction("load ptr, ptr " + slot);
    }

    std::string list_length(const std::string& list) {
        declarations.insert("declare i32 @kirx_list_len(ptr)\n");
        return instruction("call i32 @kirx_list_len(ptr " + list + ")");
    }

    std::string list_contains(const std::string& list, Type item, const std::string& needle) {
        if (!plain(item) && !item.is_numeric() && !item.is_bool() && !item.is_char() &&
            !item.is_string()) {
            return {};
        }
        declarations.insert("declare ptr @kirx_list_item(ptr, i32)\n");
        auto length = list_length(list);
        auto id = std::to_string(next++);
        jump("search" + id);
        label("search" + id);
        jump("check" + id);
        label("check" + id);
        auto index = instruction(
            std::format("phi i32 [ 0, %search{} ], [ %next{}, %element{} ]", id, id, id));
        auto more = instruction("icmp ult i32 " + index + ", " + length);
        text += std::format("  br i1 {}, label %element{}, label %done{}\n", more, id, id);
        label("element" + id);
        auto ptr = instruction("call ptr @kirx_list_item(ptr " + list + ", i32 " + index + ")");
        auto type = ir_type(item);
        auto value = instruction("load " + type + ", ptr " + ptr);
        std::string equal;
        if (item.is_string()) {
            declarations.insert("declare i32 @kirx_compare(ptr, ptr)\n");
            auto cmp = instruction("call i32 @kirx_compare(ptr " + value + ", ptr " + needle + ")");
            equal = instruction("icmp eq i32 " + cmp + ", 0");
        } else {
            equal = instruction(std::string(item.is_float() ? "fcmp oeq " : "icmp eq ") + type +
                                " " + value + ", " + needle);
        }
        text +=
            std::format("  %next{} = add i32 {}, 1\n  br i1 {}, label %done{}, label %check{}\n",
                        id, index, equal, id, id);
        label("done" + id);
        return instruction(std::format("phi i1 [ false, %check{} ], [ true, %element{} ]", id, id));
    }

    // Adapt the typed KIRX closure ABI to a uniform runtime callback. All
    // aggregates cross the C boundary by address, including the accumulator.
    std::string pairs(const BuiltinCallExpr& call, const std::string& slot) {
        auto list = instruction("load ptr, ptr " + slot);
        share(list);
        auto count = list_length(list);
        bool zip = call.builtin() == Builtin::ListZip;
        std::string second;
        if (zip) {
            second = expression(*call.args()[1]);
            if (second.empty()) {
                return {};
            }
            auto n = list_length(second);
            auto less = instruction("icmp ult i32 " + n + ", " + count);
            count = instruction("select i1 " + less + ", i32 " + n + ", i32 " + count);
        }
        auto pair = call.type().element();
        auto type = ir_type(pair);
        if (type.empty()) {
            return {};
        }
        auto dest = scratch("ptr");
        write_value("ptr", dest, "null");
        auto id = std::to_string(next++);
        jump("pairs" + id);
        label("pairs" + id);
        jump("pairtest" + id);
        label("pairtest" + id);
        auto i = instruction(
            std::format("phi i32 [ 0, %pairs{} ], [ %advance{}, %pairbody{} ]", id, id, id));
        auto more = instruction("icmp ult i32 " + i + ", " + count);
        text += std::format("  br i1 {}, label %pairbody{}, label %pairend{}\n", more, id, id);
        label("pairbody" + id);
        auto load = [&](const std::string& items, const std::string& ty) {
            declarations.insert("declare ptr @kirx_list_item(ptr, i32)\n");
            auto p = instruction("call ptr @kirx_list_item(ptr " + items + ", i32 " + i + ")");
            return instruction("load " + ty + ", ptr " + p);
        };
        auto firstType = ir_type(pair.elements()[0]), secondType = ir_type(pair.elements()[1]);
        auto left = zip ? load(list, firstType) : i;
        auto right = load(zip ? second : list, secondType);
        auto partial = instruction("insertvalue " + type + " zeroinitializer, " + firstType + " " +
                                   left + ", 0");
        auto value = instruction("insertvalue " + type + " " + partial + ", " + secondType + " " +
                                 right + ", 1");
        list_push(dest, pair, value);
        text += "  %advance" + id + " = add i32 " + i + ", 1\n";
        jump("pairtest" + id);
        label("pairend" + id);
        return instruction("load ptr, ptr " + dest);
    }

    std::string sorted(const BuiltinCallExpr& call, const std::string& slot) {
        auto list = instruction("load ptr, ptr " + slot);
        share(list);
        auto item = resolve(call.args()[0]->type().element());
        auto ty = ir_type(item);
        if (ty.empty() || collection(item)) {
            return {};
        }
        std::string fn = "null", env = "null", body;
        if (call.builtin() == Builtin::ListSortBy) {
            auto closure = expression(*call.args()[1]);
            if (closure.empty()) {
                return {};
            }
            fn = instruction("extractvalue { ptr, ptr } " + closure + ", 0");
            env = instruction("extractvalue { ptr, ptr } " + closure + ", 1");
            body = "  %less = call i1 %fn(ptr %env, " + ty + " %x, " + ty + " %y)\n";
        } else if (item.is_string()) {
            declarations.insert("declare i32 @kirx_compare(ptr, ptr)\n");
            body =
                "  %cmp = call i32 @kirx_compare(ptr %x, ptr %y)\n  %less = icmp slt i32 %cmp, 0\n";
        } else if (item.is_numeric() || item.is_char() || plain(item) || item.is_bool()) {
            body = std::string("  %less = ") +
                   (item.is_float()            ? "fcmp olt "
                    : item.is_signed_integer() ? "icmp slt "
                                               : "icmp ult ") +
                   ty + " %x, %y\n";
        } else {
            return {};
        }
        auto adapter = std::format("@less{}", next++);
        globals += "define internal i32 " + adapter +
                   "(ptr %fn, ptr %env, ptr %a, ptr %b) {\n  %x = load " + ty +
                   ", ptr %a\n  %y = load " + ty + ", ptr %b\n" + body +
                   "  %r = zext i1 %less to i32\n  ret i32 %r\n}\n";
        declarations.insert("declare ptr @kirx_sorted(ptr, ptr, ptr, ptr)\n");
        return instruction("call ptr @kirx_sorted(ptr " + list + ", ptr " + fn + ", ptr " + env +
                           ", ptr " + adapter + ")");
    }

    std::string transform(const BuiltinCallExpr& call, const std::string& slot) {
        auto op = call.builtin();
        bool parallel = op == Builtin::ListParMap || op == Builtin::ListParFilter ||
                        op == Builtin::ListParForEach || op == Builtin::ListParReduce;
        bool search = op == Builtin::ListFind || op == Builtin::ListAny || op == Builtin::ListAll;
        bool reduce = op == Builtin::ListReduce || op == Builtin::ListParReduce;
        bool filter = op == Builtin::ListFilter || op == Builtin::ListParFilter;
        bool each = op == Builtin::ListForEach || op == Builtin::ListParForEach;
        auto item = resolve(call.args()[0]->type().element());
        auto src = ir_type(item);
        auto result = search ? item : resolve(reduce || each ? call.type() : call.type().element());
        auto dst = each ? "void" : ir_type(result);
        if (src.empty() || dst.empty() || collection(item) || (!reduce && collection(result))) {
            return {};
        }
        auto list = instruction("load ptr, ptr " + slot);
        share(list);
        std::string accumulator = "null";
        if (reduce) {
            auto init = expression(*call.args()[1]);
            if (init.empty()) {
                return {};
            }
            accumulator = scratch(dst);
            write_value(dst, accumulator, init);
        }
        auto callback = expression(*call.args().back());
        if (callback.empty()) {
            return {};
        }
        auto fn = instruction("extractvalue { ptr, ptr } " + callback + ", 0");
        auto env = instruction("extractvalue { ptr, ptr } " + callback + ", 1");
        auto adapter = std::format("@adapter{}", next++);
        auto ret = filter || search ? "i1" : dst;
        globals += "define internal void " + adapter + "(ptr %f, ptr %env, ptr %in, ptr %out) {\n";
        globals += "  %x = load " + src + ", ptr %in\n";
        if (reduce) {
            globals += "  %acc = load " + dst + ", ptr %out\n";
        }
        globals += std::string(each ? "  " : "  %r = ") + "call " + ret + " %f(ptr %env, " +
                   (reduce ? dst + " %acc, " : "") + src + " %x)\n";
        if (!each) {
            globals += "  store " + ret + " %r, ptr %out\n";
        }
        globals += "  ret void\n}\n";
        declarations.insert(
            "declare ptr @kirx_transform(ptr, ptr, ptr, ptr, ptr, i64, i32, i32)\n");
        auto data = instruction(std::format(
            "call ptr @kirx_transform(ptr {}, ptr {}, ptr {}, ptr {}, ptr {}, {}, i32 {}, i32 {})",
            list, fn, env, adapter, accumulator, each ? "i64 0" : size_of(result),
            search   ? (op == Builtin::ListAll ? 5 : 4)
            : filter ? 1
            : each   ? 2
            : reduce ? 3
                     : 0,
            parallel ? 1 : 0));
        if (search) {
            if (op != Builtin::ListFind) {
                return instruction(std::string("icmp ") + (op == Builtin::ListAll ? "eq" : "ne") +
                                   " ptr " + data + ", null");
            }
            auto t = ir_type(call.type());
            auto value = scratch(t);
            write_value(t, value, "zeroinitializer");
            auto id = std::to_string(next++);
            auto found = instruction("icmp ne ptr " + data + ", null");
            text += std::format("  br i1 {}, label %found{}, label %searched{}\n", found, id, id);
            label("found" + id);
            write_value(t, value, wrap(call.type(), instruction("load " + src + ", ptr " + data)));
            jump("searched" + id);
            label("searched" + id);
            return instruction("load " + t + ", ptr " + value);
        }
        if (reduce) {
            return instruction("load " + dst + ", ptr " + accumulator);
        }
        return each ? "void" : data;
    }

    std::string collection_builtin(const BuiltinCallExpr& call) {
        auto& object = *call.args().front();
        auto item = object.type().element();
        if (ir_type(object.type()).empty()) {
            return {};
        }
        runtime = true;
        auto slot = address(object, call.builtin() != Builtin::ListAsMutPtr);
        if (slot.empty()) {
            return {};
        }
        switch (call.builtin()) {
            case Builtin::ListEnumerate:
            case Builtin::ListZip:
                return pairs(call, slot);
            case Builtin::ListSort:
            case Builtin::ListSortBy:
                return sorted(call, slot);
            case Builtin::ListFind:
            case Builtin::ListAny:
            case Builtin::ListAll:
            case Builtin::ListMap:
            case Builtin::ListFilter:
            case Builtin::ListForEach:
            case Builtin::ListReduce:
            case Builtin::ListParReduce:
            case Builtin::ListParMap:
            case Builtin::ListParFilter:
            case Builtin::ListParForEach:
                return transform(call, slot);
            case Builtin::SetItems: {
                auto value = instruction("load ptr, ptr " + slot);
                declarations.insert("declare void @kirx_list_share(ptr)\n");
                text += "  call void @kirx_list_share(ptr " + value + ")\n";
                return value;
            }
            case Builtin::SetContains:
            case Builtin::SetInsert:
            case Builtin::SetRemove: {
                auto value = expression(*call.args()[1]);
                if (value.empty()) {
                    return {};
                }
                return set_operation(slot, item, value, call.builtin());
            }
            case Builtin::ListPush: {
                auto value = own(*call.args()[1]);
                if (value.empty()) {
                    return {};
                }
                list_push(slot, item, value);
                return "void";
            }
            case Builtin::SetClear:
            case Builtin::ListClear:
                visit(call.args()[0]->type(), slot, Action::Drop);
                write_value("ptr", slot, "null");
                return "void";
            case Builtin::ListPop: {
                auto out = scratch(ir_type(item));
                declarations.insert("declare void @kirx_list_pop(ptr, ptr, i64, ptr, i32)\n");
                text += std::format("  call void @kirx_list_pop(ptr {}, ptr {}, {}, {})\n", slot,
                                    out, size_of(item), location(call.span()));
                return instruction("load " + ir_type(item) + ", ptr " + out);
            }
            case Builtin::SetLen:
            case Builtin::ListLen:
                return list_length(instruction("load ptr, ptr " + slot));
            case Builtin::ListAsPtr:
            case Builtin::ListAsMutPtr:
                declarations.insert("declare ptr @kirx_list_data(ptr, i64, i32)\n");
                return instruction(std::format("call ptr @kirx_list_data(ptr {}, {}, i32 {})", slot,
                                               size_of(item),
                                               call.builtin() == Builtin::ListAsMutPtr ? 1 : 0));
            case Builtin::ListContains: {
                auto needle = expression(*call.args()[1]);
                if (needle.empty()) {
                    return {};
                }
                return list_contains(instruction("load ptr, ptr " + slot), item, needle);
            }
            default:
                return {};
        }
    }

    std::string indexed(const IndexExpr& access, bool temporary) {
        auto array = access.object()->type();
        if (array.is_map()) {
            auto slot = address(*access.object(), temporary);
            return map_access(array, slot, expression(*access.index()),
                              access.is_write() || !temporary ? MapAccess::Write : MapAccess::Read,
                              access.span());
        }
        if ((!array.is_array() && !array.is_list()) || ir_type(array).empty()) {
            return {};
        }
        auto base = address(*access.object(), temporary);
        auto value = expression(*access.index());
        if (base.empty() || value.empty()) {
            return {};
        }
        auto indexType = access.index()->type();
        auto index = offset64(indexType, value);
        if (array.is_list()) {
            runtime = true;
            declarations.insert("declare ptr @kirx_list_at(ptr, i64, i32, i32, ptr, i32)\n");
            return instruction(
                std::format("call ptr @kirx_list_at(ptr {}, i64 {}, i32 {}, i32 {}, {})", base,
                            index, indexType.is_signed_integer() ? 1 : 0,
                            access.is_write() || !temporary ? 1 : 0, location(access.span())));
        }
        // Unsigned comparison also rejects sign-extended negative indices.
        auto valid = instruction(std::format("icmp ult i64 {}, {}", index, array.array_size()));
        auto id = std::to_string(next++);
        text += std::format("  br i1 {}, label %valid{}, label %bounds{}\n", valid, id, id);
        label("bounds" + id);
        runtime = true;
        declarations.insert("declare void @kirx_array_bounds(i32, ptr, i32) noreturn\n");
        std::string negative = "0";
        if (indexType.is_signed_integer()) {
            auto sign = instruction("icmp slt i64 " + index + ", 0");
            negative = instruction("zext i1 " + sign + " to i32");
        }
        auto span = access.span();
        const auto& file = sources.file(span.file);
        text +=
            std::format("  call void @kirx_array_bounds(i32 {}, ptr {}, i32 {})\n  unreachable\n",
                        negative, literal(file.path()), file.line_column(span.begin).line);
        label("valid" + id);
        return instruction(
            std::format("getelementptr {}, ptr {}, i64 0, i64 {}", ir_type(array), base, index));
    }

    // Materialize rvalues once for borrowed temporaries.
    std::unordered_map<unsigned, std::string> chains;

    std::string address(const Expr& e, bool temporary = false) {
        if (e.kind() == ExprKind::ChainValue) {
            auto it = chains.find(cast<ChainValueExpr>(&e)->id());
            return it == chains.end() ? std::string{} : it->second;
        }
        if (e.kind() == ExprKind::Index) {
            return indexed(*cast<IndexExpr>(&e), temporary);
        }
        if (e.kind() == ExprKind::Deref) {
            return expression(*cast<DerefExpr>(&e)->pointer());
        }
        if (e.kind() == ExprKind::StaticField) {
            auto& access = *cast<StaticFieldExpr>(&e);
            return static_field(access.field(), access.receiver_type());
        }
        if (e.kind() == ExprKind::This) {
            return self;
        }
        if (e.kind() == ExprKind::LocalRef) {
            auto it = locals.find(&cast<LocalRefExpr>(&e)->local());
            return it == locals.end() ? std::string{} : it->second;
        }
        if (e.kind() == ExprKind::Field || e.kind() == ExprKind::TupleField) {
            const auto* field = e.kind() == ExprKind::Field ? cast<FieldExpr>(&e) : nullptr;
            const auto* object = field ? field->object() : cast<TupleFieldExpr>(&e)->object();
            auto index = field ? field->field().index() : cast<TupleFieldExpr>(&e)->index();
            auto base =
                object->type().is_class() ? expression(*object) : address(*object, temporary);
            auto type = ir_type(field && field->field().owner().is_class() &&
                                        object->type().as_struct() !=
                                            field->field().owner().type().as_struct()
                                    ? field->field().owner().type()
                                    : object->type(),
                                true);
            if (field && field->field().owner().base()) {
                ++index;
            }
            if (base.empty() || type.empty()) {
                return {};
            }
            auto addr = field && native_union(field->field().owner())
                            ? base
                            : instruction(std::format("getelementptr {}, ptr {}, i32 0, i32 {}",
                                                      type, base, index));
            // An aggregate copy may have shared this field without loading it individually.
            if (collection(e.type())) {
                share(instruction("load ptr, ptr " + addr));
            }
            return addr;
        }
        if (!temporary) {
            return {};
        }
        auto value = expression(e);
        if (value.empty()) {
            return {};
        }
        auto slot = std::format("%tmp{}", next++);
        allocations += "  " + slot + " = alloca " + ir_type(e.type()) + "\n";
        write_value(ir_type(e.type()), slot, value);
        return slot;
    }

    void write_value(const std::string& type, const std::string& slot, const std::string& value) {
        text += std::format("  store {} {}, ptr {}\n", type, value, slot);
    }

    std::string aggregate(const Expr& e, const std::string& type) {
        std::string result = "zeroinitializer";
        const Struct* external =
            e.type().is_struct() && extern_records.contains(e.type().as_struct())
                ? extern_records.at(e.type().as_struct())
                : nullptr;
        if (external && native_union(*external)) {
            if (e.kind() != ExprKind::StructLiteral) {
                return {};
            }
            const auto values = cast<StructLiteralExpr>(&e)->values();
            if (values.size() > 1) {
                return ffi_unsupported("extern union literal can initialize only one member");
            }
            if (values.empty()) {
                return result;
            }
            auto v = expression(*values.front().value);
            if (v.empty()) {
                return {};
            }
            auto slot = scratch(type);
            write_value(type, slot, "zeroinitializer");
            write_value(ir_type(values.front().value->type()), slot, v);
            return instruction("load " + type + ", ptr " + slot);
        }
        bool derived = e.type().is_class() && records.at(e.type().as_struct())->base();
        if (derived) {
            auto* base = records.at(e.type().as_struct())->base();
            auto layout = ir_type(base->type(), true);
            NewExpr init{e.span(), base->type(), nullptr, {}, {}, {}};
            auto parent = aggregate(init, layout);
            if (parent.empty()) {
                return {};
            }
            result = instruction("insertvalue " + type + " zeroinitializer, " + layout + " " +
                                 parent + ", 0");
        }
        auto insert = [&](std::size_t index, const Expr& item, bool weak = false) {
            auto value = weak ? expression(item) : own(item);
            if (value.empty()) {
                return false;
            }
            result = instruction(std::format("insertvalue {} {}, {} {}, {}", type, result,
                                             ir_type(item.type()), value, index + derived));
            return true;
        };
        if (e.kind() == ExprKind::ListLiteral) {
            std::size_t i = 0;
            for (auto* item : cast<ListLiteralExpr>(&e)->elements()) {
                if (!insert(i++, *item)) {
                    return {};
                }
            }
        } else {
            auto fields =
                (external ? external : records.at(e.type().as_struct()))->fields();
            std::vector<bool> initialized(fields.size());
            for (auto entry : (e.kind() == ExprKind::New ? cast<NewExpr>(&e)->values()
                                                         : cast<StructLiteralExpr>(&e)->values())) {
                auto index = entry.field->index();
                if (!insert(index, *entry.value, entry.field->is_weak())) {
                    return {};
                }
                initialized[index] = true;
            }
            for (auto* field : fields) {
                auto actual = specialization_types.member_type(field->type(), resolve(e.type()));
                if (!initialized[field->index()] && !field->default_value() && actual.is_struct() &&
                    sema::Analysis::is_copyable(actual)) {
                    StructLiteralExpr nested{e.span(), actual, {}};
                    if (!insert(field->index(), nested)) {
                        return {};
                    }
                }
                if (!initialized[field->index()] && field->default_value() &&
                    !insert(field->index(), *field->default_value(), field->is_weak())) {
                    return {};
                }
            }
        }
        if (e.type().is_struct() && !external &&
            has_destructor(*records.at(e.type().as_struct()))) {
            result = instruction(std::format("insertvalue {} {}, i1 true, {}", type, result,
                                             records.at(e.type().as_struct())->fields().size()));
        }
        return result;
    }

    bool collection(Type t) const {
        t = resolve(t);
        return t.is_list() || t.is_map() || t.is_set();
    }

    void share(const std::string& value) {
        runtime = true;
        declarations.insert("declare void @kirx_list_share(ptr)\n");
        text += "  call void @kirx_list_share(ptr " + value + ")\n";
    }

    std::string extract(Type t, const std::string& v, int i) {
        return instruction(std::format("extractvalue {} {}, {}", ir_type(t), v, i));
    }

    std::string wrap(Type t, const std::string& v) {
        auto type = ir_type(t);
        auto present = instruction("insertvalue " + type + " zeroinitializer, i1 true, 0");
        return instruction("insertvalue " + type + " " + present + ", " + ir_type(t.element()) +
                           " " + v + ", 1");
    }

    // Immutable payload slots keep recursive enum layouts finite.
    std::string construct(const EnumCaseExpr& e) {
        auto tag = std::to_string(e.case_index());
        if (plain(e.type())) {
            return tag;
        }
        auto result = instruction("insertvalue { i32, ptr } zeroinitializer, i32 " + tag + ", 0");
        if (e.args().empty()) {
            return result;
        }
        auto slot = scratch("ptr");
        write_value("ptr", slot, "null");
        for (auto* arg : e.args()) {
            auto value = own(*arg);
            if (value.empty() || ir_type(arg->type()).empty()) {
                return {};
            }
            runtime = true;
            declarations.insert("declare ptr @kirx_payload_push(ptr, i64)\n");
            auto dest = instruction(std::format("call ptr @kirx_payload_push(ptr {}, {})", slot,
                                                size_of(arg->type())));
            write_value(ir_type(arg->type()), dest, value);
        }
        auto data = instruction("load ptr, ptr " + slot);
        return instruction("insertvalue { i32, ptr } " + result + ", ptr " + data + ", 1");
    }

    std::string payload(Type t, const std::string& v, Type field, unsigned index) {
        if (field.is_void()) {
            return "void";
        }
        if (ir_type(field).empty()) {
            return {};
        }
        runtime = true;
        declarations.insert("declare ptr @kirx_list_item(ptr, i32)\n");
        auto data = extract(t, v, 1);
        auto addr =
            instruction(std::format("call ptr @kirx_list_item(ptr {}, i32 {})", data, index));
        auto value = instruction("load " + ir_type(field) + ", ptr " + addr);
        if (field.is_list() || field.is_map() || field.is_set()) {
            declarations.insert("declare void @kirx_list_share(ptr)\n");
            text += "  call void @kirx_list_share(ptr " + value + ")\n";
        }
        return value;
    }

    std::string variant(const BuiltinCallExpr& call) {
        auto op = call.builtin();
        auto args = call.args();
        auto t = args[0]->type();
        auto v = expression(*args[0]);
        if (v.empty() || ir_type(t).empty()) {
            return {};
        }
        bool optional = t.is_optional();
        bool err = op == Builtin::ResultIsErr || op == Builtin::ResultUnwrapErr;
        auto tag = extract(t, v, 0);
        auto ok = optional ? tag : instruction("icmp eq i32 " + tag + (err ? ", 1" : ", 0"));
        auto inner = [&]() {
            if (!optional) {
                return payload(t, v, call.type(), 0);
            }
            auto data = extract(t, v, 1);
            if (collection(t.element())) {
                share(data);
            }
            return data;
        };
        switch (op) {
            case Builtin::OptionalHasValue:
            case Builtin::ResultIsOk:
            case Builtin::ResultIsErr:
                return ok;
            case Builtin::OptionalValue:
                return inner();
            case Builtin::OptionalCoalesce:
            case Builtin::ResultUnwrapOr: {
                auto type = ir_type(call.type());
                if (type.empty()) {
                    return {};
                }
                auto slot = scratch(type);
                auto id = std::to_string(next++);
                std::string other;
                // unwrap_or is eager, whereas ?? evaluates the default only on a miss.
                if (!optional) {
                    other = expression(*args[1]);
                    if (other.empty()) {
                        return {};
                    }
                }
                text += std::format("  br i1 {}, label %present{}, label %absent{}\n", ok, id, id);
                label("present" + id);
                write_value(type, slot, optional && call.type().is_optional() ? v : inner());
                jump("join" + id);
                label("absent" + id);
                if (optional) {
                    other = expression(*args[1]);
                }
                if (other.empty()) {
                    return {};
                }
                write_value(type, slot, other);
                jump("join" + id);
                label("join" + id);
                return instruction("load " + type + ", ptr " + slot);
            }
            case Builtin::OptionalUnwrap:
            case Builtin::OptionalExpect:
            case Builtin::ResultExpect:
            case Builtin::ResultUnwrap:
            case Builtin::ResultUnwrapErr: {
                auto message = args.size() > 1 ? expression(*args[1]) : "null";
                if (message.empty()) {
                    return {};
                }
                auto id = std::to_string(next++);
                text += std::format("  br i1 {}, label %good{}, label %failed{}\n", ok, id, id);
                label("failed" + id);
                runtime = true;
                declarations.insert(
                    "declare void @kirx_unwrap_fail(i32, ptr, ptr, i32) noreturn\n");
                text += std::format(
                    "  call void @kirx_unwrap_fail(i32 {}, ptr {}, {})\n  unreachable\n",
                    args.size() > 1 ? 3
                    : optional      ? 0
                    : err           ? 2
                                    : 1,
                    message, location(call.span()));
                label("good" + id);
                return inner();
            }
            default:
                return {};
        }
    }

    std::string optional_compare(const BinaryExpr& op) {
        if (op.op() != BinaryOp::Eq && op.op() != BinaryOp::Ne) {
            return {};
        }
        auto left = resolve(op.lhs()->type()), right = resolve(op.rhs()->type());
        auto item = (left.is_optional() ? left : right).element();
        auto a = expression(*op.lhs());
        auto b = expression(*op.rhs());
        if (a.empty() || b.empty()) {
            return {};
        }
        auto hasA = left.is_optional() ? extract(left, a, 0) : "true";
        auto hasB = right.is_optional() ? extract(right, b, 0) : "true";
        // A null check needs only the presence bit, even for non-comparable payloads.
        auto none = [](const Expr* e) {
            return e->kind() == ExprKind::BuiltinCall &&
                   cast<BuiltinCallExpr>(e)->builtin() == Builtin::OptionalNone;
        };
        if (none(op.lhs()) || none(op.rhs())) {
            auto has = none(op.lhs()) ? hasB : hasA;
            return op.op() == BinaryOp::Eq ? instruction("xor i1 " + has + ", true") : has;
        }
        if (left.is_optional()) {
            a = extract(left, a, 1);
        }
        if (right.is_optional()) {
            b = extract(right, b, 1);
        }
        std::string equal;
        if (item.is_string()) {
            runtime = true;
            declarations.insert("declare i32 @kirx_compare(ptr, ptr)\n");
            auto cmp = instruction("call i32 @kirx_compare(ptr " + a + ", ptr " + b + ")");
            equal = instruction("icmp eq i32 " + cmp + ", 0");
        } else if (item.is_numeric() || item.is_bool() || item.is_char() || plain(item)) {
            equal = instruction(std::string(item.is_float() ? "fcmp oeq " : "icmp eq ") +
                                ir_type(item) + " " + a + ", " + b);
        } else {
            return {};
        }
        auto same = instruction("icmp eq i1 " + hasA + ", " + hasB);
        auto values = instruction("select i1 " + hasA + ", i1 " + equal + ", i1 true");
        auto result = instruction("and i1 " + same + ", " + values);
        return op.op() == BinaryOp::Eq ? result : instruction("xor i1 " + result + ", true");
    }

    std::string heap(const std::string& type) {
        runtime = true;
        declarations.insert("declare ptr @kirx_allocate(i64)\n");
        return instruction("call ptr @kirx_allocate(i64 ptrtoint (ptr getelementptr (" + type +
                           ", ptr null, i32 1) to i64))");
    }

    // Values live in typed slots. Class/interface pointers have a shared header;
    // aggregate copies and drops visit the strong references inside their fields.
    // Generate one visitor per specialization to keep recursive values finite.
    enum class Action { Copy, Drop, Destroy };

    struct Visitor {
        Type type;
        Action action;
        std::string symbol;
    };

    std::vector<Visitor> visitors;
    std::unordered_map<const sema::Enum*, const Enum*> variants;

    bool has_destructor(const Struct& record) const {
        return std::ranges::any_of(record.methods(), [](auto* fn) { return fn->is_destructor(); });
    }

    bool managed(Type t) const {
        t = resolve(t);
        if (t.is_struct() && extern_records.contains(t.as_struct())) {
            return false;
        }
        if (t.is_array() || t.is_list() || t.is_map() || t.is_optional()) {
            return managed(t.element());
        }
        if (t.is_tuple()) {
            return std::ranges::any_of(t.elements(), [&](Type item) { return managed(item); });
        }
        return t.is_class() || t.is_function() || t.is_struct() || t.is_result() ||
               (t.is_enum() && !plain(t));
    }

    std::string visitor(Type t, Action action) {
        t = resolve(t);
        for (const auto& v : visitors) {
            if (v.type == t && v.action == action) {
                return v.symbol;
            }
        }
        auto symbol = std::format("@ownership.{}", visitors.size());
        visitors.push_back({t, action, symbol});
        return symbol;
    }

    void visit(Type t, const std::string& slot, Action action) {
        if (managed(t)) {
            text += "  call void " + visitor(t, action) + "(ptr " + slot + ")\n";
        }
    }

    void visit_variant(Type t, Action action) {
        auto tag = instruction("load i32, ptr %slot");
        auto data = instruction("load ptr, ptr " + member(ir_type(t), "%slot", 1));
        auto item = [&](Type field, std::size_t index) {
            if (managed(field)) {
                runtime = true;
                declarations.insert("declare ptr @kirx_list_item(ptr, i32)\n");
                auto slot = instruction(
                    std::format("call ptr @kirx_list_item(ptr {}, i32 {})", data, index));
                visit(field, slot, action);
            }
        };
        auto n = t.is_result() ? 2U : variants.at(t.as_enum())->cases().size();
        for (std::size_t i = 0; i < n; ++i) {
            auto match = instruction("icmp eq i32 " + tag + ", " + std::to_string(i));
            text +=
                std::format("  br i1 {}, label %case{}, label %next{}\ncase{}:\n", match, i, i, i);
            if (t.is_result()) {
                item(i == 0 ? t.element() : t.key(), 0);
            } else {
                auto fields = variants.at(t.as_enum())->cases()[i].fields;
                for (auto j = fields.size(); j > 0; --j) {
                    item(fields[j - 1].type, j - 1);
                }
            }
            text += std::format("  br label %next{}\nnext{}:\n", i, i);
        }
    }

    bool emit_visitor(Visitor v) {
        auto t = v.type;
        auto action = v.action;
        auto layout = ir_type(t, action == Action::Destroy);
        if (layout.empty()) {
            return false;
        }
        text += "define internal void " + v.symbol + "(ptr %slot) {\n";
        if ((t.is_class() && action != Action::Destroy) || t.is_function()) {
            auto slot = t.is_function() ? member(layout, "%slot", 1) : "%slot";
            auto value = instruction("load ptr, ptr " + slot);
            std::string op = action == Action::Copy ? "@kirx_retain" : "@kirx_release";
            runtime = true;
            declarations.insert("declare void " + op + "(ptr)\n");
            text += "  call void " + op + "(ptr " + value + ")\n";
        } else if (t.is_optional()) {
            auto present = instruction("load i1, ptr %slot");
            text += "  br i1 " + present + ", label %some, label %done\nsome:\n";
            visit(t.element(), member(layout, "%slot", 1), action);
            text += "  br label %done\ndone:\n";
        } else if (t.is_list() || t.is_map()) {
            auto handle = instruction("load ptr, ptr %slot");
            runtime = true;
            declarations.insert("declare void @kirx_visit(ptr, ptr)\n");
            text += "  call void @kirx_visit(ptr " + handle + ", ptr " +
                    visitor(t.element(), action) + ")\n";
        } else if (t.is_array()) {
            // Keep code size independent of the array length.
            text += "  br label %loop\nloop:\n  %index = phi i64 [ " +
                    std::to_string(t.array_size()) +
                    ", %0 ], [ %prev, %body ]\n"
                    "  %end = icmp eq i64 %index, 0\n"
                    "  br i1 %end, label %done, label %body\nbody:\n"
                    "  %prev = sub i64 %index, 1\n";
            visit(t.element(),
                  instruction("getelementptr " + layout + ", ptr %slot, i32 0, i64 %prev"), action);
            text += "  br label %loop\ndone:\n";
        } else if (t.is_tuple()) {
            for (auto i = t.elements().size(); i > 0; --i) {
                visit(t.elements()[i - 1], member(layout, "%slot", static_cast<unsigned>(i - 1)),
                      action);
            }
        } else if (t.is_result() || t.is_enum()) {
            // A zero-filled uninitialized or moved-from slot has no payload.
            auto data = instruction("load ptr, ptr " + member(layout, "%slot", 1));
            auto present = instruction("icmp ne ptr " + data + ", null");
            text += "  br i1 " + present + ", label %payload, label %done\npayload:\n";
            visit_variant(t, action);
            text += "  br label %done\ndone:\n";
        } else {
            auto& record = *records.at(t.as_struct());
            bool guarded = t.is_struct() && action != Action::Copy && has_destructor(record);
            if (guarded) {
                auto flag = member(layout, "%slot", static_cast<unsigned>(record.fields().size()));
                auto live = instruction("load i1, ptr " + flag);
                text += "  br i1 " + live + ", label %live, label %done\nlive:\n";
                write_value("i1", flag, "false");
            }
            if (action != Action::Copy) {
                for (auto* fn : record.methods()) {
                    if (fn->is_destructor()) {
                        auto name = specialize(*fn, {}, t);
                        if (name.empty()) {
                            return false;
                        }
                        text += "  call void @" + name + "(ptr %slot)\n";
                    }
                }
            }
            auto fields = record.fields();
            for (auto i = fields.size(); i > 0; --i) {
                auto* field = fields[i - 1];
                auto field_type = specialization_types.member_type(field->type(), t);
                if (!field->is_weak() && managed(field_type)) {
                    auto slot =
                        member(layout, "%slot", field->index() + (record.base() != nullptr));
                    visit(field_type, slot, action == Action::Copy ? Action::Copy : Action::Drop);
                }
            }
            if (record.base()) {
                visit(record.base()->type(), "%slot", Action::Destroy);
            }
            if (guarded) {
                text += "  br label %done\ndone:\n";
            }
        }
        text += "  ret void\n}\n";
        return true;
    }

    struct Temporary {
        Type type;
        std::string value;
        std::string slot;
    };

    std::vector<Temporary> temporaries;

    // A conditional expression can skip construction altogether. Zero and clear
    // spill slots so cleanup also works at joins and on repeated loop iterations.
    std::string temporary(Type t, const std::string& value) {
        if (managed(t) && !value.empty()) {
            auto type = ir_type(t);
            auto slot = scratch(type);
            allocations += "  store " + type + " zeroinitializer, ptr " + slot + "\n";
            write_value(type, slot, value);
            temporaries.push_back({resolve(t), value, slot});
        }
        return value;
    }

    void finish_expression() {
        for (auto it = temporaries.rbegin(); it != temporaries.rend(); ++it) {
            visit(it->type, it->slot, Action::Drop);
            write_value(ir_type(it->type), it->slot, "zeroinitializer");
        }
        temporaries.clear();
    }

    void acquire(Type t, const std::string& value) {
        if (managed(t)) {
            auto slot = scratch(ir_type(t));
            write_value(ir_type(t), slot, value);
            visit(t, slot, Action::Copy);
        }
    }

    void take(const Expr& e, const std::string& value) {
        auto t = resolve(e.type());
        if (value.empty() || !managed(t)) {
            return;
        }
        if (sema::Analysis::is_copyable(t)) {
            acquire(t, value);
        } else if (auto* ref = dyn_cast<LocalRefExpr>(&e)) {
            store(ref->local(), "zeroinitializer");
        } else {
            // Move-only rvalues transfer their ownership, including the drop flag.
            for (auto it = temporaries.rbegin(); it != temporaries.rend(); ++it) {
                if (it->value == value) {
                    write_value(ir_type(t), it->slot, "zeroinitializer");
                    break;
                }
            }
        }
    }

    std::string own(const Expr& e) {
        auto value = expression(e);
        take(e, value);
        return value;
    }

    std::string argument(const Expr& e) {
        // A copyable parameter is retained by the callee (including adapters).
        return sema::Analysis::is_copyable(resolve(e.type())) ? expression(e) : own(e);
    }

    std::string object_storage(const std::string& layout, std::size_t tag,
                               const std::string& drop) {
        runtime = true;
        declarations.insert("declare ptr @kirx_object(i64, i64, ptr)\n");
        return instruction(std::format("call ptr @kirx_object(i64 ptrtoint (ptr getelementptr ({}, "
                                       "ptr null, i32 1) to i64), i64 {}, ptr {})",
                                       layout, tag, drop));
    }

    // All class references point to the payload. The base is its first member,
    // and the word immediately before it identifies the most-derived type.
    std::string object_ptr(Type type, const std::string& layout, const std::string& value) {
        type = resolve(type);
        auto tag = std::ranges::find(concrete, type) - concrete.begin();
        if (static_cast<std::size_t>(tag) == concrete.size()) {
            concrete.push_back(type);
        }
        auto ptr = object_storage(layout, static_cast<std::size_t>(tag),
                                  visitor(type, type.is_class() ? Action::Destroy : Action::Drop));
        write_value(layout, ptr, value);
        return ptr;
    }

    static bool matches(const Function& a, const Function& b) {
        return !a.is_static() && !a.is_constructor() && !a.is_destructor() &&
               a.name() == b.name() && a.is_const() == b.is_const() &&
               a.return_type() == b.return_type() &&
               std::ranges::equal(a.params(), b.params(), [](auto* x, auto* y) {
                   return x->type() == y->type() && x->is_ref() == y->is_ref() &&
                          x->is_const_ref() == y->is_const_ref();
               });
    }

    // A call may appear before any of its receiver types are instantiated.
    // Index a per-method table and fill it once specialization reaches a fixed point.
    std::string dispatch(const Function& method, const std::string& receiver) {
        auto slot = std::ranges::find(dispatch_slots, &method) - dispatch_slots.begin();
        if (static_cast<std::size_t>(slot) == dispatch_slots.size()) {
            dispatch_slots.push_back(&method);
        }
        auto header = instruction("getelementptr i64, ptr " + receiver + ", i32 -1");
        auto tag = instruction("load i64, ptr " + header);
        auto ptr =
            instruction(std::format("getelementptr ptr, ptr @dispatch.{}, i64 {}", slot, tag));
        return instruction("load ptr, ptr " + ptr);
    }

    bool finish_jobs() {
        std::size_t emitted = 0;
        std::size_t visited = 0;
        for (;;) {
            while (emitted < jobs.size()) {
                if (!function(jobs[emitted++])) {
                    return false;
                }
            }
            bindings.clear();
            while (visited < visitors.size()) {
                if (!emit_visitor(visitors[visited++])) {
                    return false;
                }
            }
            std::string tables;
            for (std::size_t slot = 0; slot < dispatch_slots.size(); ++slot) {
                auto& method = *dispatch_slots[slot];
                tables += std::format("@dispatch.{} = private constant [{} x ptr] [", slot,
                                      concrete.size());
                bool first = true;
                for (auto type : concrete) {
                    bool eligible = false;
                    const Function* impl = nullptr;
                    for (auto* r = records.at(type.as_struct()); r; r = r->base()) {
                        if (r == method.owner() ||
                            std::ranges::find(r->interfaces(), method.owner()) !=
                                r->interfaces().end()) {
                            eligible = true;
                        }
                        if (!impl) {
                            for (auto* m : r->methods()) {
                                if (matches(*m, method)) {
                                    impl = m;
                                    break;
                                }
                            }
                        }
                    }
                    tables += first ? "ptr " : ", ptr ";
                    first = false;
                    if (!eligible) {
                        tables += "null";
                    } else {
                        auto target = impl ? specialize(*impl, {}, type) : "";
                        if (target.empty()) {
                            return false;
                        }
                        tables += "@" + target;
                    }
                }
                tables += "]\n";
            }
            if (emitted == jobs.size()) {
                globals += tables;
                return true;
            }
        }
    }

    std::string instance(const NewExpr& e) {
        auto layout = ir_type(e.type(), true);
        if (layout.empty()) {
            return {};
        }
        auto init = aggregate(e, layout);
        if (init.empty()) {
            return {};
        }
        auto ptr = object_ptr(e.type(), layout, init);
        if (auto* ctor = e.constructor()) {
            auto name = specialize(*ctor, {}, e.type());
            if (name.empty() || ctor->params().size() != e.args().size()) {
                return {};
            }
            std::vector<std::string> values(e.args().size());
            for (std::size_t i = 0; i < values.size(); ++i) {
                auto j = e.order().empty() ? i : e.order()[i];
                auto* p = ctor->params()[j];
                auto* arg = e.args()[j];
                auto ref = p->is_ref() || p->is_const_ref();
                auto v = ref ? address(*arg, p->is_const_ref()) : argument(*arg);
                if (v.empty()) {
                    return {};
                }
                values[j] = ", " + (ref ? "ptr" : ir_type(arg->type())) + " " + v;
            }
            text += "  call void @" + name + "(ptr " + ptr;
            for (auto& value : values) {
                text += value;
            }
            text += ")\n";
        }
        return ptr;
    }

    std::string environment(const LambdaExpr& lambda) {
        std::string fields;
        for (auto cap : lambda.captures()) {
            auto type = cap.by_ref ? "ptr" : ir_type(cap.local->type());
            if (type.empty()) {
                return {};
            }
            fields += type + ", ";
        }
        if (lambda.captures_this()) {
            if (!owner) {
                return {};
            }
            fields += ir_type(owner->type()) + ", ";
        }
        return "{ " + fields + "i8 }";
    }

    std::string member(const std::string& layout, const std::string& env, unsigned index) {
        return instruction(
            std::format("getelementptr {}, ptr {}, i32 0, i32 {}", layout, env, index));
    }

    std::string closure(const LambdaExpr& lambda, bool async = false) {
        auto layout = environment(lambda);
        if (layout.empty()) {
            return {};
        }
        auto drop = std::format("@drop.env.{}", next++);
        auto empty = lambda.captures().empty() && !lambda.captures_this();
        auto env = empty ? "null" : object_storage(layout, 0, drop);
        std::string drops;
        auto capture = [&](Type t, unsigned index) {
            if (managed(t)) {
                drops = std::format("  %c{} = getelementptr {}, ptr %env, i32 0, i32 {}\n"
                                    "  call void {}(ptr %c{})\n",
                                    index, layout, index, visitor(t, Action::Drop), index) +
                        drops;
            }
        };
        unsigned i = 0;
        for (auto cap : lambda.captures()) {
            if (!locals.contains(cap.local)) {
                return {};
            }
            auto slot = locals.at(cap.local);
            auto type = ir_type(cap.local->type());
            auto value = cap.by_ref ? slot : instruction("load " + type + ", ptr " + slot);
            if (!cap.by_ref && collection(resolve(cap.local->type()))) {
                share(value);
            }
            if (!cap.by_ref) {
                if (cap.owns) {
                    write_value(type, slot, "zeroinitializer");
                } else {
                    acquire(cap.local->type(), value);
                }
                capture(cap.local->type(), i);
            }
            write_value(cap.by_ref ? "ptr" : type, member(layout, env, i++), value);
        }
        if (lambda.captures_this()) {
            auto type = ir_type(owner->type());
            auto value = owner->is_class() ? self : instruction("load " + type + ", ptr " + self);
            acquire(owner->type(), value);
            capture(owner->type(), i);
            write_value(type, member(layout, env, i), value);
        }
        if (!empty) {
            globals +=
                "define internal void " + drop + "(ptr %env) {\n" + drops + "  ret void\n}\n";
        }
        auto name = std::format("lambda.{}", jobs.size());
        jobs.push_back({name, nullptr, &lambda, bindings, owner, async});
        return temporary(lambda.type(), instruction("insertvalue { ptr, ptr } { ptr @" + name +
                                                    ", ptr null }, ptr " + env + ", 1"));
    }

    std::string invoke(const InvokeExpr& e) {
        auto callee = expression(*e.callee());
        if (callee.empty()) {
            return {};
        }
        auto fn = instruction("extractvalue { ptr, ptr } " + callee + ", 0");
        auto env = instruction("extractvalue { ptr, ptr } " + callee + ", 1");
        std::string args = "ptr " + env;
        for (auto* arg : e.args()) {
            auto value = argument(*arg);
            if (value.empty()) {
                return {};
            }
            args += ", " + ir_type(arg->type()) + " " + value;
        }
        if (e.type().is_void()) {
            text += "  call void " + fn + "(" + args + ")\n";
            return "void";
        }
        if (ir_type(e.type()).empty()) {
            return {};
        }
        return instruction("call " + ir_type(e.type()) + " " + fn + "(" + args + ")");
    }

    // Only an opaque C ABI crosses from LLVM into the C++ compiler. In
    // particular, C++ aggregate layout and return conventions never cross it.
    std::string cpp_boundary_type(Type t, bool pointee = false) const {
        using enum TypeKind;
        switch (t.kind()) {
            case Void:
                return "void";
            case Bool:
                return "bool";
            case Char:
                return "char32_t";
            case I8:
                return "std::int8_t";
            case I16:
                return "std::int16_t";
            case I32:
                return "std::int32_t";
            case I64:
                return "std::int64_t";
            case U8:
                return "std::uint8_t";
            case U16:
                return "std::uint16_t";
            case U32:
                return "std::uint32_t";
            case U64:
                return "std::uint64_t";
            case ISize:
                return "std::intptr_t";
            case USize:
                return "std::uintptr_t";
            case F32:
                return "float";
            case F64:
                return "double";
            case String:
                return pointee ? "" : "::kirx::rt::String";
            case Struct: {
                auto it = extern_records.find(t.as_struct());
                return it != extern_records.end() ? std::string(it->second->cpp_name()) : "";
            }
            case Pointer: {
                auto e = cpp_boundary_type(t.element(), true);
                return e.empty() ? "" : e + (t.is_const_pointer() ? " const*" : "*");
            }
            case CFunction: {
                if (!c_callback_type(t)) {
                    return {};
                }
                auto signature = cpp_boundary_type(t.return_type()) + "(";
                std::string separator;
                for (auto param : t.params()) {
                    signature += separator + cpp_boundary_type(param);
                    separator = ", ";
                }
                return "std::add_pointer_t<" + signature + ")>";
            }
            default:
                return {};
        }
    }

    bool c_callback_type(Type type) const {
        auto scalar = [&](Type t) {
            return t.is_numeric() || t.is_bool() || t.is_char() ||
                   (t.is_pointer() && !cpp_boundary_type(t.element(), true).empty());
        };
        return (type.return_type().is_void() || scalar(type.return_type())) &&
               std::ranges::all_of(type.params(), scalar);
    }

    // Bindgen currently describes C unions using extern struct syntax. Only
    // these two public Vulkan unions are modeled until the syntax carries an
    // explicit union marker. The bridge verifies the actual C++ header.
    static bool native_union(const Struct& record) {
        return record.cpp_name() == "::VkClearValue" || record.cpp_name() == "::VkClearColorValue";
    }

    struct ExternLayout {
        const Struct* record;
        std::string llvm;
        std::vector<std::string> fields;
    };

    std::vector<ExternLayout> extern_layouts;
    std::vector<const Struct*> checking_extern;

    bool native_field(Type t) const {
        if (t.is_array()) {
            return native_field(t.element());
        }
        if (t.is_struct()) {
            return extern_records.contains(t.as_struct());
        }
        return t.is_numeric() || t.is_char() || t.is_pointer() || t.is_c_function();
    }

    std::string native_layout(const Struct& record) {
        for (const auto& prior : extern_layouts) {
            if (prior.record == &record) {
                return prior.llvm;
            }
        }
        if (record.fields().empty() || !record.methods().empty() ||
            !record.static_fields().empty() ||
            std::ranges::find(checking_extern, &record) != checking_extern.end()) {
            return ffi_unsupported("extern cpp record values are not supported: " +
                                   std::string(record.cpp_name()));
        }
        checking_extern.push_back(&record);
        std::vector<std::string> fields;
        std::string layout = "{ ";
        for (const auto* field : record.fields()) {
            auto type = native_field(field->type()) ? ir_type(field->type()) : "";
            if (type.empty()) {
                checking_extern.pop_back();
                return ffi_unsupported(
                    "unsupported extern cpp field layout: " + std::string(record.cpp_name()) + "." +
                    std::string(field->name()));
            }
            if (!fields.empty()) {
                layout += ", ";
            }
            layout += type;
            fields.push_back(std::move(type));
        }
        checking_extern.pop_back();
        // Vulkan's color/depth unions both occupy four 32-bit words.
        layout = native_union(record) ? "[4 x i32]" : layout + " }";
        extern_layouts.push_back({&record, layout, std::move(fields)});
        runtime = true;
        return layout;
    }

    std::string field_abi_type(Type t) const {
        if (t.is_array()) {
            return std::format("std::type_identity_t<{}[{}]>", field_abi_type(t.element()),
                               t.array_size());
        }
        if (t.is_struct()) {
            return std::string(extern_records.at(t.as_struct())->cpp_name());
        }
        // Field storage for both C object pointers and C function pointers is
        // an LLVM ptr. The verifier still checks the native pointer size.
        if (t.is_pointer() || t.is_c_function()) {
            return "void*";
        }
        return cpp_boundary_type(t);
    }

    void finish_ffi_layouts() {
        if (extern_layouts.empty()) {
            return;
        }
        std::string checks = "define internal void @kirx.check.native.layouts() {\n";
        for (std::size_t i = 0; i < extern_layouts.size(); ++i) {
            const auto& item = extern_layouts[i];
            const auto& record = *item.record;
            auto symbol = std::format("kirx_ffi_layout_{}", i);
            std::string signature = "i64, i64, ptr, i32";
            std::string params = "std::uint64_t size, std::uint64_t alignment, const char* path, "
                                 "std::uint32_t line";
            std::string args =
                std::format("i64 ptrtoint (ptr getelementptr ({}, ptr null, i32 1) to i64), "
                            "i64 ptrtoint (ptr getelementptr ({{ i8, {} }}, ptr null, i32 0, i32 "
                            "1) to i64), {}",
                            item.llvm, item.llvm, location(record.span()));
            std::string assertions;
            std::string mismatch = "size != sizeof(T) || alignment != alignof(T)";
            for (std::size_t j = 0; j < record.fields().size(); ++j) {
                const auto& field = *record.fields()[j];
                auto field_name = std::string(field.name());
                auto number = std::to_string(j);
                signature += ", i64, i64";
                params += ", std::uint64_t offset" + number + ", std::uint64_t size" + number;
                auto offset = native_union(record)
                                  ? std::string("i64 0")
                                  : std::format("i64 ptrtoint (ptr getelementptr ({}, ptr null, "
                                                "i32 0, i32 {}) to i64)",
                                                item.llvm, j);
                args +=
                    ", " + offset +
                    std::format(", i64 ptrtoint (ptr getelementptr ({}, ptr null, i32 1) to i64)",
                                item.fields[j]);
                assertions += std::format(
                    "    static_assert(kirx_ffi_compatible<{}, decltype(T::{})>(), "
                    "\"incompatible native field {}.{}\");\n",
                    field_abi_type(field.type()), field_name, record.cpp_name(), field_name);
                mismatch +=
                    std::format(" || offset{} != offsetof(T, {}) || size{} != sizeof(T::{})", j,
                                field_name, j, field_name);
            }
            declarations.insert("declare void @" + symbol + "(" + signature + ")\n");
            checks += "  call void @" + symbol + "(" + args + ")\n";
            cpp_bridge_defs += std::format(
                "extern \"C\" void {}({}) noexcept {{\n"
                "    using T = {};\n"
                "    static_assert(std::is_trivial_v<T> && std::is_standard_layout_v<T> && "
                "std::is_aggregate_v<T>, \"nontrivial external record\");\n"
                "    static_assert({}std::is_union_v<T>, \"unsupported external union layout\");\n"
                "{}"
                "    if ({}) {{\n"
                "        ::kirx::rt::panic_at(\"incompatible LLVM layout for {}\", path, line);\n"
                "    }}\n}}\n\n",
                symbol, params, record.cpp_name(), native_union(record) ? "" : "!", assertions,
                mismatch, record.cpp_name());
        }
        globals += checks + "  ret void\n}\n";
        // Layout checks precede all user statements (including FFI or callbacks).
        // Main is first in the reachability queue. The layout list is not
        // finalized until all reachable functions and visitors are lowered.
        text.insert(main_entry, "  call void @kirx.check.native.layouts()\n");
    }

    std::size_t main_entry = 0;
    std::string cpp_bridge_defs;
    std::unordered_map<const sema::Struct*, const Struct*> extern_records;
    std::set<std::string> ffi_symbols;

    std::string ffi_prepare(const Function& fn) {
        if (fn.owner() || !names.contains(&fn) || !fn.is_extern()) {
            return ffi_unsupported("unsupported extern cpp declaration: " + std::string(fn.name()));
        }
        auto result = fn.return_type();
        auto ret = cpp_boundary_type(result);
        if (ret.empty() || (result.is_struct() && ir_type(result).empty())) {
            return ffi_unsupported("unsupported extern cpp return type: " +
                                   std::string(fn.cpp_name()));
        }
        auto name = "kirx_ffi_" + names.at(&fn).substr(5); // kirx.<number>
        if (ffi_symbols.contains(name)) {
            return name;
        }
        std::string args, aliases, params, decl;
        for (std::size_t i = 0; i < fn.params().size(); ++i) {
            const auto& param = *fn.params()[i];
            auto kind = param.type();
            auto cpp = cpp_boundary_type(kind);
            if (cpp.empty() || (kind.is_struct() && ir_type(kind).empty()) ||
                (param.is_ref() && kind.is_string()) ||
                ((param.is_ref() || param.is_const_ref()) && kind.is_bool())) {
                // LLVM's i1 storage does not guarantee C++ bool object representation.
                return ffi_unsupported(
                    "unsupported extern cpp parameter: " + std::string(fn.cpp_name()) + " (" +
                    std::string(param.name()) + ")");
            }
            auto index = std::to_string(i);
            auto alias = "T" + index;
            auto arg = "a" + index;
            if (!kind.is_string() && !kind.is_bool()) {
                aliases += "    using " + alias + " = " + cpp + ";\n";
            }
            params += "void* " + arg + ", ";
            decl += "ptr, ";
            if (!args.empty()) {
                args += ", ";
            }
            if (param.is_ref()) {
                args += "*static_cast<" + alias + "*>(" + arg + ")";
            } else if (param.is_const_ref() && !kind.is_string()) {
                args += "::kirx::rt::to_cpp(*static_cast<" + alias + " const*>(" + arg + "))";
            } else if (kind.is_string()) {
                args += "::kirx::rt::to_cpp(kirx_ffi_text(" + arg + "))";
            } else if (kind.is_bool()) {
                args += "(*static_cast<unsigned char const*>(" + arg + ") != 0)";
            } else {
                args += "::kirx::rt::to_cpp(kirx_ffi_load<" + alias + ">(" + arg + "))";
            }
        }
        ffi_symbols.insert(name);
        runtime = true;
        declarations.insert("declare void @" + name + "(" + decl + "ptr, ptr, i32)\n");
        auto symbol = fn.cpp_name();
        auto display = symbol.starts_with("::") ? symbol.substr(2) : symbol;
        // A macro must be evaluated without a leading ::, e.g. #define LIMIT 100.
        std::string call =
            fn.is_constant() ? std::string(display) : std::format("{}({})", symbol, args);
        if (fn.is_constant() && display.contains("::")) {
            call = std::string(symbol);
        }
        cpp_bridge_defs += "extern \"C\" void " + name + "(" + params +
                           (result.is_void() ? "[[maybe_unused]] " : "") +
                           "void* out, const char* path, std::uint32_t line) noexcept {\n" +
                           aliases + "    try {\n";
        if (result.is_void()) {
            cpp_bridge_defs += "        " + call + ";\n";
        } else {
            cpp_bridge_defs +=
                "        auto result = ::kirx::rt::from_cpp<" + ret + ">(" + call + ");\n";
            if (result.is_string()) {
                cpp_bridge_defs += "        auto view = result.view();\n"
                                   "        auto handle = kirx_text(view.data(), view.size());\n"
                                   "        kirx_ffi_store(out, handle);\n";
            } else if (result.is_bool()) {
                cpp_bridge_defs +=
                    "        kirx_ffi_store(out, static_cast<unsigned char>(result));\n";
            } else {
                cpp_bridge_defs += "        kirx_ffi_store(out, result);\n";
            }
        }
        cpp_bridge_defs += "    } catch (const std::exception& e) {\n"
                           "        ::kirx::rt::cpp_exception_at(\"" +
                           std::string(display) +
                           "\", e.what(), path, line);\n"
                           "    } catch (...) {\n"
                           "        ::kirx::rt::cpp_exception_at(\"" +
                           std::string(display) +
                           "\", nullptr, path, line);\n"
                           "    }\n}\n\n";
        return name;
    }

    std::string ffi_pass(Type type, const std::string& value) {
        auto ty = ir_type(type);
        if (type.is_string()) {
            return value;
        }
        if (type.is_bool()) {
            auto ptr = scratch("i8");
            write_value("i8", ptr, instruction("zext i1 " + value + " to i8"));
            return ptr;
        }
        auto ptr = scratch(ty);
        write_value(ty, ptr, value);
        return ptr;
    }

    std::string ffi_invoke(const Function& fn, const std::string& name,
                           const std::vector<std::string>& slots, source::Span span) {
        auto result = fn.return_type();
        auto type = ir_type(result);
        auto out = result.is_void() ? "null" : scratch(result.is_bool() ? "i8" : type);
        std::string args;
        for (const auto& s : slots) {
            args += "ptr " + s + ", ";
        }
        text += "  call void @" + name + "(" + args + "ptr " + out + ", " + location(span) + ")\n";
        if (result.is_void()) {
            return "void";
        }
        if (result.is_string()) {
            ++string_operations;
        }
        if (result.is_bool()) {
            auto value = instruction("load i8, ptr " + out);
            return instruction("icmp ne i8 " + value + ", 0");
        }
        return instruction("load " + type + ", ptr " + out);
    }

    std::string ffi_call(const CallExpr& e) {
        const auto& fn = e.callee();
        auto name = ffi_prepare(fn);
        if (name.empty() || e.args().size() != fn.params().size()) {
            return {};
        }
        std::vector<std::string> args(e.args().size());
        for (std::size_t i = 0; i < args.size(); ++i) {
            auto j = e.order().empty() ? i : e.order()[i];
            const auto& p = *fn.params()[j];
            const auto& arg = *e.args()[j];
            auto type = p.type();
            auto value = p.is_ref() || (p.is_const_ref() && !type.is_string())
                             ? address(arg, p.is_const_ref())
                             : expression(arg);
            if (value.empty()) {
                return {};
            }
            args[j] = p.is_ref() || p.is_const_ref() ? value : ffi_pass(type, value);
        }
        return ffi_invoke(fn, name, args, e.span());
    }

    std::string ffi_function_value(const FunctionRefExpr& e) {
        const auto& fn = e.function();
        auto name = ffi_prepare(fn);
        if (name.empty() || fn.is_constant()) {
            return {};
        }
        for (auto* p : fn.params()) {
            if (p->is_ref() || p->is_const_ref()) {
                return {};
            }
        }
        // IR-native adapter for a Kirx first-class function. The bridge itself
        // is the same one used at a direct call site.
        auto outer = std::exchange(text, {});
        auto outer_allocations = std::exchange(allocations, {});
        auto adapter = "@" + names.at(&fn) + ".ffi." + std::to_string(next++);
        auto ret = fn.return_type().is_void() ? "void" : ir_type(fn.return_type());
        text = "define internal " + ret + " " + adapter + "(ptr %env";
        for (std::size_t i = 0; i < fn.params().size(); ++i) {
            text += ", " + ir_type(fn.params()[i]->type()) + " %a" + std::to_string(i);
        }
        text += ") {\n";
        auto entry = text.size();
        std::vector<std::string> args;
        for (std::size_t i = 0; i < fn.params().size(); ++i) {
            args.push_back(ffi_pass(fn.params()[i]->type(), "%a" + std::to_string(i)));
        }
        auto value = ffi_invoke(fn, name, args, e.span());
        text += "  ret " + ret + (ret == "void" ? "" : " " + value) + "\n}\n";
        text.insert(entry, allocations);
        globals += std::exchange(text, std::move(outer));
        allocations = std::move(outer_allocations);
        return "{ ptr " + adapter + ", ptr null }";
    }

    std::string c_callback(const FunctionRefExpr& e) {
        const auto& fn = e.function();
        if (!c_callback_type(e.type()) || fn.is_extern()) {
            return {};
        }
        auto target = reachable(fn);
        if (target.empty()) {
            return {};
        }
        auto symbol = "@" + target + ".callback";
        if (ffi_symbols.insert(symbol).second) {
            // Sign/zero extension matches Clang's ABI for small integers and bool.
            auto extension = [](Type t) -> std::string_view {
                if (t.is_bool()) {
                    return "zeroext ";
                }
                if (t.is_integer() && t.bit_width() < 32) {
                    return t.is_signed_integer() ? "signext " : "zeroext ";
                }
                return "";
            };
            auto result = fn.return_type();
            auto ret = result.is_void() ? "void" : ir_type(result);
            globals +=
                "define internal " + std::string(extension(result)) + ret + " " + symbol + "(";
            std::string args = "ptr null";
            for (std::size_t i = 0; i < fn.params().size(); ++i) {
                auto t = fn.params()[i]->type();
                auto param = ir_type(t);
                auto value = "%a" + std::to_string(i);
                if (i) {
                    globals += ", ";
                }
                globals += param + " " + std::string(extension(t)) + value;
                args += ", " + param + " " + value;
            }
            globals += std::string(") {\n  ") + (result.is_void() ? "" : "%r = ") + "call " + ret +
                       " @" + names.at(&fn) + "(" + args + ")\n  ret " + ret +
                       (result.is_void() ? "" : " %r") + "\n}\n";
        }
        runtime = true;
        declarations.insert("declare void @kirx_register_c_callback()\n");
        text += "  call void @kirx_register_c_callback()\n";
        return symbol;
    }

    std::string ffi_source(const Module& module) const {
        if (cpp_bridge_defs.empty()) {
            return {};
        }
        std::string cpp = "// C++ ABI bridge for the LLVM backend. No Kirx bodies in this file.\n"
                          "#include <kirx/cpp.hpp>\n"
                          "#include <cstdint>\n"
                          "#include <cstddef>\n"
                          "#include <cstring>\n"
                          "#include <exception>\n"
                          "#include <type_traits>\n";
        std::set<std::string> includes;
        for (const auto& m : module.modules()) {
            for (const auto& h : m.cpp_includes) {
                if (includes.insert(h).second) {
                    cpp += h.starts_with('<') ? "#include " + h + "\n" : "#include \"" + h + "\"\n";
                }
            }
        }
        cpp += "\nstatic_assert(sizeof(void*) == 8, \"the Kirx LLVM ABI requires 64-bit pointers\");\n"
               "extern \"C\" const ::kirx::rt::String* kirx_text(const char*, std::uint64_t);\n"
               "namespace {\n"
               "[[maybe_unused]] const ::kirx::rt::String& kirx_ffi_text(const void* data) {\n"
               "    static const ::kirx::rt::String empty;\n"
               "    return data ? *static_cast<const ::kirx::rt::String*>(data) : empty;\n"
               "}\n"
               "template <class T> T kirx_ffi_load(const void* data) {\n"
               "    T value;\n"
               "    std::memcpy(&value, data, sizeof(value));\n"
               "    return value;\n"
               "}\n"
               "template <class T> void kirx_ffi_store(void* data, T value) {\n"
               "    std::memcpy(data, &value, sizeof(value));\n"
               "}\n"
               "template <class Bound, class Native> consteval bool kirx_ffi_compatible() {\n"
               "    using A = std::remove_cv_t<Bound>;\n"
               "    using B = std::remove_cv_t<Native>;\n"
               "    if constexpr (std::is_same_v<A, B>) return true;\n"
               "    else if constexpr (std::is_array_v<A> && std::is_array_v<B>)\n"
               "        return std::extent_v<A> == std::extent_v<B> &&\n"
               "               kirx_ffi_compatible<std::remove_extent_t<A>, std::remove_extent_t<B>>();\n"
               "    else if constexpr (std::is_pointer_v<A> && std::is_pointer_v<B>)\n"
               "        return sizeof(A) == sizeof(B) && alignof(A) == alignof(B);\n"
               "    else if constexpr (std::is_integral_v<A> && !std::is_same_v<A, bool> &&\n"
               "                       ((std::is_integral_v<B> && !std::is_same_v<B, bool>) ||\n"
               "                        std::is_enum_v<B>))\n"
               "        return sizeof(A) == sizeof(B) && alignof(A) == alignof(B);\n"
               "    else return false;\n"
               "}\n"
               "} // namespace\n\n";
        return cpp + cpp_bridge_defs;
    }

    std::string reachable(const Function& fn) {
        auto it = names.find(&fn);
        if (it == names.end() || fn.is_extern()) {
            return {};
        }
        if (queued.insert(&fn).second) {
            jobs.push_back({it->second, &fn, nullptr, {}, fn.owner()});
        }
        return it->second;
    }

    std::string specialize(const Function& fn, std::span<const Type> args,
                           Type receiver = TypeKind::Error) {
        if (args.empty() && !(fn.owner() && fn.owner()->is_generic())) {
            return reachable(fn);
        }
        if (args.size() != fn.type_params().size()) {
            return {};
        }
        Bindings types;
        if (fn.owner() && fn.owner()->is_generic()) {
            auto params = fn.owner()->type_params();
            auto actual = resolve(receiver).args();
            if (actual.size() != params.size()) {
                return {};
            }
            for (std::size_t i = 0; i < params.size(); ++i) {
                types.emplace_back(params[i], actual[i]);
            }
        }
        for (std::size_t i = 0; i < args.size(); ++i) {
            auto actual = resolve(args[i]);
            if (ir_type(actual).empty()) {
                return {};
            }
            types.emplace_back(fn.type_params()[i], actual);
        }
        for (auto& job : jobs) {
            if (job.fn == &fn && job.types == types) {
                return job.name;
            }
        }
        auto name = std::format("generic.{}", jobs.size());
        jobs.push_back({name, &fn, nullptr, types, fn.owner()});
        return name;
    }

    std::string atomic_call(const BuiltinCallExpr& call, const std::vector<std::string>& args) {
        auto op = call.builtin();
        auto item =
            resolve((op == Builtin::AtomicNew ? call.type() : call.args()[0]->type()).element());
        auto type = item.is_bool() ? "i8" : ir_type(item);
        if (type.empty()) {
            return {};
        }
        auto operand = [&](std::size_t i) {
            return type + " " +
                   (item.is_bool() ? instruction("zext i1 " + args[i] + " to i8") : args[i]);
        };
        auto address = op == Builtin::AtomicNew ? heap(type) : args[0];
        if (op == Builtin::AtomicNew || op == Builtin::AtomicStore) {
            auto value = operand(args.size() - 1);
            text += "  store atomic " + value + ", ptr " + address + " seq_cst, align 8\n";
            return op == Builtin::AtomicNew ? address : "void";
        }
        if (op == Builtin::AtomicCompareExchange) {
            auto expected = operand(1);
            auto desired = operand(2);
            auto pair = instruction("cmpxchg ptr " + address + ", " + expected + ", " + desired +
                                    " seq_cst seq_cst");
            return instruction("extractvalue { " + type + ", i1 } " + pair + ", 1");
        }
        std::string value;
        if (op == Builtin::AtomicLoad) {
            value = instruction("load atomic " + type + ", ptr " + address + " seq_cst, align 8");
        } else {
            std::string operation = op == Builtin::AtomicExchange   ? "xchg"
                                    : op == Builtin::AtomicFetchAdd ? "add"
                                                                    : "sub";
            value = instruction("atomicrmw " + operation + " ptr " + address + ", " + operand(1) +
                                " seq_cst");
        }
        return item.is_bool() ? instruction("trunc i8 " + value + " to i1") : value;
    }

    // Transform adapters keep aggregate values inside IR. Only pointers cross the C ABI.
    std::string task_adapter(Type callback) {
        auto params = callback.params();
        auto result = callback.return_type();
        auto ret = result.is_void() ? "void" : ir_type(result);
        if (ret.empty() || params.size() > 1) {
            return {};
        }
        auto name = std::format("@task{}", next++);
        std::string body =
            "define internal void " + name + "(ptr %fn, ptr %env, ptr %in, ptr %out) {\n";
        std::string args = "ptr %env";
        if (!params.empty()) {
            auto type = ir_type(params[0]);
            if (type.empty()) {
                return {};
            }
            body += "  %x = load " + type + ", ptr %in\n";
            if (collection(params[0])) {
                declarations.insert("declare void @kirx_list_share(ptr)\n");
                body += "  call void @kirx_list_share(ptr %x)\n";
            }
            args += ", " + type + " %x";
        }
        body += std::string(result.is_void() ? "  " : "  %r = ") + "call " + ret + " %fn(" + args +
                ")\n";
        if (!result.is_void()) {
            body += "  store " + ret + " %r, ptr %out\n";
        }
        globals += body + "  ret void\n}\n";
        return name;
    }

    // Let LLVM spill locals and intermediate SSA values across each await.
    // The runtime owns the output slot and the C++ task that drives this frame.
    void begin_coroutine() {
        if (coro_end.empty()) {
            // LLVM 18 added the results token; LLVM 22 dropped the i1 result.
            const unsigned version = clang_major ? clang_major() : 19;
            const std::string ret = version >= 22 ? "void" : "i1";
            const bool results = version >= 18;
            declarations.insert("declare " + ret + " @llvm.coro.end(ptr, i1" +
                                (results ? ", token" : "") + ")\n");
            coro_end = "  call " + ret + " @llvm.coro.end(ptr null, i1 false" +
                       (results ? ", token none" : "") + ")\n";
            declarations.insert("declare token @llvm.coro.id(i32, ptr, ptr, ptr)\n"
                                "declare i64 @llvm.coro.size.i64()\n"
                                "declare ptr @llvm.coro.begin(token, ptr)\n"
                                "declare i8 @llvm.coro.suspend(token, i1)\n"
                                "declare ptr @llvm.coro.free(token, ptr)\n"
                                "declare void @llvm.coro.resume(ptr)\n"
                                "declare ptr @malloc(i64)\n"
                                "declare void @free(ptr)\n");
            globals += "define internal void @kirx.resume(ptr %frame) {\n"
                       "  call void @llvm.coro.resume(ptr %frame)\n"
                       "  ret void\n}\n";
        }
        text += "  %id = call token @llvm.coro.id(i32 0, ptr null, ptr null, ptr null)\n"
                "  %size = call i64 @llvm.coro.size.i64()\n"
                "  %mem = call ptr @malloc(i64 %size)\n"
                "  %frame = call ptr @llvm.coro.begin(token %id, ptr %mem)\n";
        void_return = "  br label %async.done\n";
    }

    void end_coroutine() {
        text += "async.done:\n"
                "  %mem.free = call ptr @llvm.coro.free(token %id, ptr %frame)\n"
                "  call void @free(ptr %mem.free)\n"
                "  br label %async.yield\n"
                "async.yield:\n";
        text += coro_end;
        text += "  ret void\n";
    }

    std::string concurrency(const BuiltinCallExpr& call) {
        runtime = true;
        auto op = call.builtin();
        // As in C++, a named callback is a normal function, not an async body.
        auto* async =
            op == Builtin::ScopeAsync ? dyn_cast<LambdaExpr>(call.args().back()) : nullptr;
        std::vector<std::string> args;
        for (auto* arg : call.args()) {
            auto value = arg == async ? closure(*async, true) : expression(*arg);
            if (value.empty()) {
                return {};
            }
            args.push_back(value);
        }
        if (op >= Builtin::AtomicNew && op <= Builtin::AtomicCompareExchange) {
            return atomic_call(call, args);
        }
        threads = true;
        auto invoke = [&](std::string ret, std::string name, std::string signature,
                          std::string operands) {
            declarations.insert("declare " + ret + " @kirx_" + name + "(" + signature + ")\n");
            auto code = "call " + ret + " @kirx_" + name + "(" + operands + ")";
            if (ret != "void") {
                return instruction(code);
            }
            text += "  " + code + "\n";
            return std::string("void");
        };
        if (op == Builtin::ChannelNew) {
            return invoke("ptr", "channel_new", "", "");
        }
        auto receiver = "ptr " + args[0];
        if (op == Builtin::ChannelClose) {
            return invoke("void", "channel_close", "ptr", receiver);
        }
        if (op == Builtin::HandleReady) {
            return instruction("icmp ne i32 " + invoke("i32", "ready", "ptr", receiver) + ", 0");
        }
        auto result = call.type();
        auto type = result.is_void() ? "void" : ir_type(result);
        if (type.empty()) {
            return {};
        }
        if (op == Builtin::ThreadScope || op == Builtin::ScopeSpawn || op == Builtin::ScopeAsync ||
            op == Builtin::HandleThen || op == Builtin::MutexUpdate) {
            auto fn = instruction("extractvalue { ptr, ptr } " + args.back() + ", 0");
            auto env = instruction("extractvalue { ptr, ptr } " + args.back() + ", 1");
            if (op == Builtin::ThreadScope) {
                auto scope = invoke("ptr", "scope_begin", "", "");
                auto code = "call " + type + " " + fn + "(ptr " + env + ", ptr " + scope + ")";
                std::string value = "void";
                if (result.is_void()) {
                    text += "  " + code + "\n";
                } else {
                    value = instruction(code);
                }
                invoke("void", "scope_end", "ptr", "ptr " + scope);
                return value;
            }
            auto callback = call.args().back()->type();
            auto bytes =
                callback.return_type().is_void() ? "i64 0" : size_of(callback.return_type());
            if (async) {
                return invoke("ptr", "async", "ptr, ptr, ptr, ptr, i64",
                              receiver + ", ptr " + fn + ", ptr " + env + ", ptr @kirx.resume, " +
                                  bytes);
            }
            auto adapter = task_adapter(callback);
            if (adapter.empty()) {
                return {};
            }
            return invoke(op == Builtin::MutexUpdate ? "void" : "ptr",
                          op == Builtin::MutexUpdate  ? "mutex_update"
                          : op == Builtin::HandleThen ? "then"
                                                      : "spawn",
                          "ptr, ptr, ptr, ptr, i64",
                          receiver + ", ptr " + adapter + ", ptr " + fn + ", ptr " + env + ", " +
                              bytes);
        }
        if (op == Builtin::MutexNew || op == Builtin::MutexSet || op == Builtin::ChannelSend) {
            auto item = call.args().back()->type();
            auto ty = ir_type(item);
            if (ty.empty()) {
                return {};
            }
            auto slot = scratch(ty);
            write_value(ty, slot, args.back());
            auto data = "ptr " + slot + ", " + size_of(item);
            if (op == Builtin::MutexNew) {
                return invoke("ptr", "mutex_new", "ptr, i64", data);
            }
            return invoke("void", op == Builtin::MutexSet ? "mutex_set" : "channel_send",
                          "ptr, ptr, i64", receiver + ", " + data);
        }
        const bool suspend = coroutine && op == Builtin::HandleAwait;
        std::string slot;
        if (suspend) {
            invoke("void", "await", "ptr, ptr, ptr", "ptr %point, ptr %frame, " + receiver);
            auto state = instruction("call i8 @llvm.coro.suspend(token none, i1 false)");
            auto resume = "resume" + std::to_string(next++);
            text += "  switch i8 " + state + ", label %async.yield [ i8 0, label %" + resume +
                    " i8 1, label %async.done ]\n";
            label(resume);
            if (result.is_void()) {
                return "void";
            }
            slot = invoke("ptr", "await_value", "ptr", "ptr %point");
        } else {
            slot = result.is_void() ? "null" : scratch(type);
        }
        if (op == Builtin::ChannelReceive) {
            write_value(type, slot, "zeroinitializer");
            auto present = invoke("i32", "channel_receive", "ptr, ptr, i64",
                                  receiver + ", ptr " + member(type, slot, 1) + ", " +
                                      size_of(result.element()));
            write_value("i1", slot, instruction("icmp ne i32 " + present + ", 0"));
        } else if (!suspend) {
            invoke("void", op == Builtin::MutexGet ? "mutex_get" : "join", "ptr, ptr, i64",
                   receiver + ", ptr " + slot + ", " +
                       (result.is_void() ? "i64 0" : size_of(result)));
        }
        if (result.is_void()) {
            return "void";
        }
        auto value = instruction("load " + type + ", ptr " + slot);
        if (collection(result)) {
            share(value);
        }
        return value;
    }

    std::string native_call(const BuiltinCallExpr& call) {
        auto name = call.native();
        bool math = name.starts_with("math_");
        bool test = name.starts_with("test_");
        bool file =
            test || name.starts_with("io_") || name.starts_with("fs_") || name.starts_with("time_");
        bool document = name.starts_with("json_");
        bool child = name == "process_run";
        files |= file;
        json |= document;
        process |= child;
        if (!file && !document && !child && !math && !name.starts_with("str_") &&
            !name.starts_with("char_") && name != "bytes_utf8") {
            return {};
        }
        auto t = call.type();
        auto type = t.is_void() ? "void" : ir_type(t);
        if (type.empty()) {
            return {};
        }
        runtime = true;
        if (!math) {
            ++string_operations;
        }
        auto symbol = "@kirx_native_" + std::string(name) + (math ? "_" + type : "");
        std::string signature, values;
        auto add = [&](const std::string& ty, const std::string& value) {
            if (!signature.empty()) {
                signature += ", ";
                values += ", ";
            }
            signature += ty;
            values += ty + " " + value;
        };
        for (auto* arg : call.args()) {
            auto value = expression(*arg);
            if (value.empty()) {
                return {};
            }
            if (child && arg->type().is_optional()) {
                add("i32", instruction("zext i1 " + extract(arg->type(), value, 0) + " to i32"));
                add("ptr", extract(arg->type(), value, 1));
            } else if (arg->type().is_bool()) {
                add("i32", instruction("zext i1 " + value + " to i32"));
            } else {
                add(ir_type(arg->type()), value);
            }
        }
        if (test) {
            if (call.args().size() == 2) {
                auto item = call.args().front()->type();
                symbol += item.is_char() ? "_char" : item.is_bool() ? "_bool" : "_" + ir_type(item);
            }
            signature += ", ptr, i32";
            values += ", " + location(call.span());
        }
        // C ABI returns presence separately so no aggregate crosses the ABI.
        std::string slot;
        if (t.is_optional() || t.is_result()) {
            slot = scratch(type);
            write_value(type, slot, "zeroinitializer");
            add("ptr", member(type, slot, 1));
        }
        auto result = t.is_result() || t.is_optional() || t.is_bool() ? "i32" : type;
        declarations.insert("declare " + result + " " + symbol + "(" + signature + ")\n");
        auto invoke = "call " + result + " " + symbol + "(" + values + ")";
        if (t.is_void()) {
            text += "  " + invoke + "\n";
            return "void";
        }
        auto value = instruction(invoke);
        if (t.is_result()) {
            write_value("i32", slot, value);
            return instruction("load " + type + ", ptr " + slot);
        }
        if (!t.is_optional() && !t.is_bool()) {
            return value;
        }
        auto flag = instruction("icmp ne i32 " + value + ", 0");
        if (t.is_bool()) {
            return flag;
        }
        write_value("i1", slot, flag);
        return instruction("load " + type + ", ptr " + slot);
    }

    std::string expression(const Expr& e) {
        auto value = evaluate(e);
        switch (e.kind()) {
            case ExprKind::New:
            case ExprKind::Call:
            case ExprKind::MethodCall:
            case ExprKind::Invoke:
            case ExprKind::StructLiteral:
            case ExprKind::ListLiteral:
            case ExprKind::EnumCase:
                return temporary(e.type(), value);
            case ExprKind::BuiltinCall: {
                auto op = cast<BuiltinCallExpr>(&e)->builtin();
                if (op == Builtin::Box || op == Builtin::ListPop || op == Builtin::WeakLock) {
                    return temporary(e.type(), value);
                }
                break;
            }
            default:
                break;
        }
        return value;
    }

    std::string evaluate(const Expr& e) {
        if (e.kind() == ExprKind::ChainValue) {
            auto slot = address(e);
            if (slot.empty()) {
                return {};
            }
            auto value = instruction("load " + ir_type(e.type()) + ", ptr " + slot);
            if (collection(e.type())) {
                share(value);
            }
            return value;
        }
        if (e.kind() == ExprKind::Chain) {
            auto& c = *cast<ChainExpr>(&e);
            auto base = address(*c.object(), true);
            auto object = ir_type(c.object()->type());
            auto type = ir_type(e.type());
            bool effect = e.type().is_void();
            if (base.empty() || object.empty() || (!effect && type.empty())) {
                return {};
            }
            auto has = instruction("load i1, ptr " + base);
            auto id = std::to_string(next++);
            std::string slot;
            if (!effect) {
                slot = scratch(type);
                write_value(type, slot, "zeroinitializer");
            }
            text += std::format("  br i1 {}, label %chain{}, label %donechain{}\n", has, id, id);
            label("chain" + id);
            chains[c.id()] =
                instruction("getelementptr " + object + ", ptr " + base + ", i32 0, i32 1");
            auto value = expression(*c.inner());
            chains.erase(c.id());
            if (value.empty()) {
                return {};
            }
            if (!effect) {
                write_value(type, slot,
                            c.inner()->type() == e.type() ? value : wrap(e.type(), value));
            }
            jump("donechain" + id);
            label("donechain" + id);
            return effect ? "void" : instruction("load " + type + ", ptr " + slot);
        }
        if (e.kind() == ExprKind::AddrOf) {
            return address(*cast<AddrOfExpr>(&e)->place());
        }
        if (e.kind() == ExprKind::New) {
            return instance(*cast<NewExpr>(&e));
        }
        if (e.kind() == ExprKind::Lambda) {
            return closure(*cast<LambdaExpr>(&e));
        }
        if (e.kind() == ExprKind::Invoke) {
            return invoke(*cast<InvokeExpr>(&e));
        }
        if (e.kind() == ExprKind::This && e.type().is_class()) {
            return self;
        }
        if (e.kind() == ExprKind::FunctionRef) {
            auto& fn = cast<FunctionRefExpr>(&e)->function();
            if (!names.contains(&fn) || fn.owner() || names.at(&fn) == "main") {
                return {};
            }
            const auto& ref = *cast<FunctionRefExpr>(&e);
            if (e.type().is_c_function()) {
                return c_callback(ref);
            }
            if (fn.is_extern()) {
                return ffi_function_value(ref);
            }
            auto target = reachable(fn);
            return target.empty() ? "" : "{ ptr @" + target + ", ptr null }";
        }
        if (e.kind() == ExprKind::StringConst) {
            return string_literal(cast<StringConstExpr>(&e)->value());
        }
        if (e.kind() == ExprKind::CharConst) {
            return std::to_string(static_cast<std::uint32_t>(cast<CharConstExpr>(&e)->value()));
        }
        if (e.kind() == ExprKind::Interpolate) {
            return interpolate(*cast<InterpolateExpr>(&e));
        }
        if (e.kind() == ExprKind::BoolConst) {
            return cast<BoolConstExpr>(&e)->value() ? "true" : "false";
        }
        if (e.kind() == ExprKind::BuiltinCall) {
            auto& call = *cast<BuiltinCallExpr>(&e);
            if (call.builtin() >= Builtin::MutexNew && call.builtin() <= Builtin::HandleReady) {
                return concurrency(call);
            }
            if (call.builtin() == Builtin::Native) {
                return native_call(call);
            }
            if (call.builtin() == Builtin::PointerReadCString) {
                auto ptr = expression(*call.args().front());
                if (ptr.empty()) {
                    return {};
                }
                auto safe = instruction("select i1 " + instruction("icmp eq ptr " + ptr +
                                        ", null") + ", ptr " + literal("") + ", ptr " + ptr);
                runtime = true;
                ++string_operations;
                declarations.insert("declare i64 @strlen(ptr)\n");
                declarations.insert("declare ptr @kirx_text(ptr, i64)\n");
                auto length = instruction("call i64 @strlen(ptr " + safe + ")");
                return instruction("call ptr @kirx_text(ptr " + safe + ", i64 " + length + ")");
            }
            if (call.builtin() == Builtin::WeakLock) {
                auto value = expression(*call.args()[0]);
                if (value.empty()) {
                    return {};
                }
                runtime = true;
                declarations.insert("declare ptr @kirx_weak_lock(ptr)\n");
                auto ptr = instruction("call ptr @kirx_weak_lock(ptr " +
                                       extract(e.type(), value, 1) + ")");
                auto has = instruction("icmp ne ptr " + ptr + ", null");
                auto result = wrap(e.type(), ptr);
                return instruction("insertvalue " + ir_type(e.type()) + " " + result + ", i1 " +
                                   has + ", 0");
            }
            if (call.builtin() == Builtin::Box) {
                auto& item = *call.args().front();
                auto type = resolve(item.type());
                auto layout = ir_type(type);
                auto value = own(item);
                if (layout.empty() || value.empty() || !type.is_struct()) {
                    return {};
                }
                return object_ptr(type, layout, value);
            }
            if (call.builtin() == Builtin::OptionalNone) {
                if (e.type().is_pointer() || e.type().is_c_function()) {
                    return "null";
                }
                if (e.type().is_optional() && !ir_type(e.type()).empty()) {
                    return "zeroinitializer";
                }
            }
            if (call.builtin() == Builtin::OptionalWrap) {
                auto value = expression(*call.args()[0]);
                if (value.empty() || ir_type(e.type()).empty()) {
                    return {};
                }
                return wrap(e.type(), value);
            }
            if (!call.args().empty() &&
                (call.args()[0]->type().is_optional() || call.args()[0]->type().is_result())) {
                return variant(call);
            }
            if (!call.args().empty() && call.args().front()->type().is_map()) {
                return map_builtin(call);
            }
            if (!call.args().empty() &&
                (call.args().front()->type().is_list() || call.args().front()->type().is_set())) {
                return collection_builtin(call);
            }
            if (call.builtin() == Builtin::StringChars) {
                auto input = expression(*call.args()[0]);
                if (input.empty()) {
                    return {};
                }
                runtime = true;
                declarations.insert("declare ptr @kirx_chars(ptr)\n");
                return instruction("call ptr @kirx_chars(ptr " + input + ")");
            }
            if (call.builtin() == Builtin::StringSplit) {
                auto input = expression(*call.args()[0]);
                auto sep = expression(*call.args()[1]);
                if (input.empty() || sep.empty()) {
                    return {};
                }
                runtime = true;
                declarations.insert("declare ptr @kirx_split(ptr, ptr, ptr, i32)\n");
                return instruction(std::format("call ptr @kirx_split(ptr {}, ptr {}, {})", input,
                                               sep, location(call.span())));
            }
        }
        const auto type = ir_type(e.type());
        if (type.empty() && !(e.type().is_void() &&
                              (e.kind() == ExprKind::Call || e.kind() == ExprKind::MethodCall))) {
            return {};
        }
        if (e.kind() == ExprKind::EnumCase) {
            return construct(*cast<EnumCaseExpr>(&e));
        }
        if (e.kind() == ExprKind::CaseTest) {
            auto* test = cast<CaseTestExpr>(&e);
            auto v = expression(*test->value());
            if (v.empty()) {
                return {};
            }
            auto t = test->value()->type();
            auto tag = plain(t) ? v : extract(t, v, 0);
            return instruction("icmp eq i32 " + tag + ", " + std::to_string(test->case_index()));
        }
        if (e.kind() == ExprKind::CaseField) {
            auto* field = cast<CaseFieldExpr>(&e);
            auto v = expression(*field->value());
            if (v.empty()) {
                return {};
            }
            return payload(field->value()->type(), v, e.type(), field->field_index());
        }
        if (e.kind() == ExprKind::Convert) {
            return convert(*cast<ConvertExpr>(&e));
        }
        if (e.kind() == ExprKind::FloatConst) {
            const auto value = cast<FloatConstExpr>(&e)->value();
            const double exact =
                type == "float" ? static_cast<double>(static_cast<float>(value)) : value;
            return std::format("0x{:016X}", std::bit_cast<std::uint64_t>(exact));
        }
        if (e.kind() == ExprKind::IntConst) {
            const auto* c = cast<IntConstExpr>(&e);
            return e.type().is_signed_integer() ? std::to_string(c->signed_value())
                                                : std::to_string(c->unsigned_value());
        }
        if (e.kind() == ExprKind::Unary) {
            const auto* unary = cast<UnaryExpr>(&e);
            const auto operand = expression(*unary->operand());
            if (operand.empty()) {
                return {};
            }
            if (e.type().is_float()) {
                return instruction("fneg " + type + " " + operand);
            }
            return instruction(
                (unary->op() == UnaryOp::Neg ? "sub " + type + " 0, " : "xor " + type + " -1, ") +
                operand);
        }
        if (e.kind() == ExprKind::StructLiteral || e.kind() == ExprKind::ListLiteral) {
            if (e.type().is_map()) {
                return map_literal(*cast<ListLiteralExpr>(&e));
            }
            if (e.type().is_list() || e.type().is_set()) {
                return list_literal(*cast<ListLiteralExpr>(&e));
            }
            return aggregate(e, type);
        }
        if (e.kind() == ExprKind::BuiltinCall) {
            auto& call = *cast<BuiltinCallExpr>(&e);
            if (call.builtin() == Builtin::StringLen || call.builtin() == Builtin::StringContains) {
                runtime = true;
                auto lhs = expression(*call.args()[0]);
                if (lhs.empty()) {
                    return {};
                }
                if (call.builtin() == Builtin::StringLen) {
                    declarations.insert("declare i32 @kirx_length(ptr)\n");
                    return instruction("call i32 @kirx_length(ptr " + lhs + ")");
                }
                if (!call.args()[1]->type().is_string()) {
                    return {};
                }
                auto rhs = expression(*call.args()[1]);
                if (rhs.empty()) {
                    return {};
                }
                declarations.insert("declare i32 @kirx_contains(ptr, ptr)\n");
                auto found =
                    instruction("call i32 @kirx_contains(ptr " + lhs + ", ptr " + rhs + ")");
                return instruction("icmp ne i32 " + found + ", 0");
            }
            if (call.args().size() != 1 || !call.args()[0]->type().is_array()) {
                return {};
            }
            auto& array = *call.args()[0];
            auto ptr = address(array, true);
            if (ptr.empty()) {
                return {};
            }
            if (call.builtin() == Builtin::ListLen) {
                return std::to_string(array.type().array_size());
            }
            if (call.builtin() == Builtin::ListAsPtr || call.builtin() == Builtin::ListAsMutPtr) {
                return ptr;
            }
            return {};
        }
        if (e.kind() == ExprKind::Deref || e.kind() == ExprKind::Index ||
            e.kind() == ExprKind::StaticField || e.kind() == ExprKind::LocalRef ||
            e.kind() == ExprKind::This || e.kind() == ExprKind::Field ||
            e.kind() == ExprKind::TupleField) {
            auto slot = address(e, true);
            if (slot.empty()) {
                return {};
            }
            auto loaded = instruction("load " + type + ", ptr " + slot);
            if (collection(e.type())) {
                runtime = true;
                declarations.insert("declare void @kirx_list_share(ptr)\n");
                text += "  call void @kirx_list_share(ptr " + loaded + ")\n";
            }
            return loaded;
        }
        if (e.kind() == ExprKind::CompoundAssign) {
            const auto* update = cast<CompoundAssignExpr>(&e);
            auto slot = address(*update->target());
            if (slot.empty()) {
                return {};
            }
            auto old = instruction("load " + type + ", ptr " + slot);
            BinaryExpr operation{e.span(), e.type(), update->op(), update->target(),
                                 update->value()};
            auto value = arithmetic(operation, old, type);
            if (!value.empty()) {
                write_value(type, slot, value);
            }
            return value;
        }
        if (e.kind() == ExprKind::Assign) {
            const auto& assign = *cast<AssignExpr>(&e);
            auto* field = dyn_cast<FieldExpr>(assign.target());
            bool weak = field && field->field().is_weak();
            auto value = weak ? expression(*assign.value()) : own(*assign.value());
            auto slot = address(*assign.target());
            if (value.empty() || slot.empty()) {
                return {};
            }
            if (!weak) {
                visit(assign.target()->type(), slot, Action::Drop);
            }
            write_value(type, slot, value);
            return value;
        }
        if (e.kind() == ExprKind::IncDec) {
            auto* inc = cast<IncDecExpr>(&e);
            auto slot = address(*inc->target());
            if (slot.empty() || !e.type().is_numeric()) {
                return {};
            }
            auto old = instruction("load " + type + ", ptr " + slot);
            auto updated = instruction(std::format("{}{} {} {}, {}", e.type().is_float() ? "f" : "",
                                                   inc->is_increment() ? "add" : "sub", type, old,
                                                   e.type().is_float() ? "1.0" : "1"));
            write_value(type, slot, updated);
            return inc->is_prefix() ? updated : old;
        }
        if (e.kind() == ExprKind::Call || e.kind() == ExprKind::MethodCall) {
            auto* method = e.kind() == ExprKind::MethodCall ? cast<MethodCallExpr>(&e) : nullptr;
            auto* call = method ? nullptr : cast<CallExpr>(&e);
            const auto& callee = method ? method->method() : call->callee();
            if (callee.is_extern()) {
                return call ? ffi_call(*call)
                            : ffi_unsupported("extern cpp methods are not supported: " +
                                              std::string(callee.name()));
            }
            auto name = specialize(callee, method ? method->type_args() : call->type_args(),
                                   method && method->object() ? method->object()->type()
                                                              : Type{TypeKind::Error});
            auto inputs = method ? method->args() : call->args();
            auto order = method ? method->order() : call->order();
            bool dynamic = method && (callee.is_virtual() || callee.owner()->is_interface());
            std::string target = "@" + name;
            if ((!dynamic && name.empty()) || inputs.size() != callee.params().size()) {
                return {};
            }
            std::string args = (!callee.owner() && name != "main") ? "ptr null" : "";
            if (method && !callee.is_static()) {
                if (!method->object()) {
                    return {};
                }
                auto receiver = method->object()->type().is_class()
                                    ? expression(*method->object())
                                    : address(*method->object(), true);
                if (receiver.empty()) {
                    return {};
                }
                if (dynamic) {
                    target = dispatch(callee, receiver);
                    if (target.empty()) {
                        return {};
                    }
                }
                args = "ptr " + receiver;
            }
            // Evaluate in source order, pass in parameter order.
            std::vector<std::string> values(inputs.size());
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                auto j = order.empty() ? i : order[i];
                auto* param = callee.params()[j];
                bool borrowed = param->is_ref() || param->is_const_ref();
                auto value =
                    borrowed ? address(*inputs[j], param->is_const_ref()) : argument(*inputs[j]);
                if (value.empty()) {
                    return {};
                }
                values[j] = (borrowed ? "ptr" : ir_type(inputs[j]->type())) + " " + value;
            }
            for (auto& value : values) {
                if (!args.empty()) {
                    args += ", ";
                }
                args += value;
            }
            if (e.type().is_void()) {
                text += std::format("  call {} {}({})\n", name == "main" ? "i32" : "void", target,
                                    args);
                return "void";
            }
            return instruction(std::format("call {} {}({})", type, target, args));
        }
        if (e.kind() != ExprKind::Binary) {
            return {};
        }
        const auto& op = *cast<BinaryExpr>(&e);
        if (resolve(op.lhs()->type()).is_optional() || resolve(op.rhs()->type()).is_optional()) {
            return optional_compare(op);
        }
        if (resolve(op.lhs()->type()).is_result() ||
            (resolve(op.lhs()->type()).is_enum() && !plain(resolve(op.lhs()->type())))) {
            return {};
        }
        if (resolve(op.lhs()->type()).is_map() || resolve(op.lhs()->type()).is_set() ||
            resolve(op.lhs()->type()).is_list() || resolve(op.lhs()->type()).is_array() ||
            resolve(op.lhs()->type()).is_tuple() || resolve(op.lhs()->type()).is_struct()) {
            return {};
        }
        const auto lhs = expression(*op.lhs());
        if (lhs.empty()) {
            return {};
        }
        if (op.op() == BinaryOp::LogicalAnd || op.op() == BinaryOp::LogicalOr) {
            const bool both = op.op() == BinaryOp::LogicalAnd;
            const auto id = std::to_string(next++);
            const auto short_path = "short" + id;
            const auto right_path = "right" + id;
            text += std::format("  br i1 {}, label %{}, label %{}\n", lhs,
                                both ? right_path : short_path, both ? short_path : right_path);
            label(short_path);
            jump("end" + id);
            label(right_path);
            const auto rhs = expression(*op.rhs());
            if (rhs.empty()) {
                return {};
            }
            jump("computed" + id);
            label("computed" + id);
            jump("end" + id);
            label("end" + id);
            return instruction(
                std::format("phi i1 [ {}, %{} ], [ {}, %computed{} ]", !both, short_path, rhs, id));
        }
        return arithmetic(op, lhs, type);
    }

    std::string arithmetic(const BinaryExpr& op, const std::string& lhs, const std::string& type) {
        auto rhs = expression(*op.rhs());
        if (rhs.empty()) {
            return {};
        }
        return binary_value(op, lhs, rhs, type);
    }

    std::string binary_value(const BinaryExpr& op, const std::string& lhs, const std::string& rhs,
                             const std::string& type) {
        if (resolve(op.lhs()->type()).is_string()) {
            if (!resolve(op.rhs()->type()).is_string()) {
                return {};
            }
            if (op.op() == BinaryOp::Add) {
                return concat(lhs, rhs);
            }
            std::string predicate;
            switch (op.op()) {
                case BinaryOp::Eq:
                    predicate = "eq";
                    break;
                case BinaryOp::Ne:
                    predicate = "ne";
                    break;
                case BinaryOp::Lt:
                    predicate = "slt";
                    break;
                case BinaryOp::Le:
                    predicate = "sle";
                    break;
                case BinaryOp::Gt:
                    predicate = "sgt";
                    break;
                case BinaryOp::Ge:
                    predicate = "sge";
                    break;
                default:
                    return {};
            }
            runtime = true;
            declarations.insert("declare i32 @kirx_compare(ptr, ptr)\n");
            auto cmp = instruction("call i32 @kirx_compare(ptr " + lhs + ", ptr " + rhs + ")");
            return instruction("icmp " + predicate + " i32 " + cmp + ", 0");
        }
        if (resolve(op.lhs()->type()).is_pointer() || resolve(op.lhs()->type()).is_c_function()) {
            if (op.op() == BinaryOp::Eq || op.op() == BinaryOp::Ne) {
                return instruction("icmp " + std::string(op.op() == BinaryOp::Eq ? "eq" : "ne") +
                                   " ptr " + lhs + ", " + rhs);
            }
            if (resolve(op.lhs()->type()).is_c_function()) {
                return {};
            }
            auto element = ir_type(resolve(op.lhs()->type()).element());
            if (element.empty() || !resolve(op.rhs()->type()).is_integer() ||
                (op.op() != BinaryOp::Add && op.op() != BinaryOp::Sub)) {
                return {};
            }
            auto offset = offset64(resolve(op.rhs()->type()), rhs);
            if (op.op() == BinaryOp::Sub) {
                offset = instruction("sub i64 0, " + offset);
            }
            return instruction(
                std::format("getelementptr {}, ptr {}, i64 {}", element, lhs, offset));
        }
        // No nsw/nuw: release arithmetic wraps.
        const auto binary = [&](std::string_view opcode) {
            return instruction(
                std::format("{} {} {}, {}", opcode, ir_type(resolve(op.lhs()->type())), lhs, rhs));
        };
        if (resolve(op.lhs()->type()).is_float()) {
            switch (op.op()) {
                case BinaryOp::Add:
                    return binary("fadd");
                case BinaryOp::Sub:
                    return binary("fsub");
                case BinaryOp::Mul:
                    return binary("fmul");
                case BinaryOp::Div:
                    return binary("fdiv");
                case BinaryOp::Eq:
                    return binary("fcmp oeq");
                case BinaryOp::Ne:
                    return binary("fcmp une");
                case BinaryOp::Lt:
                    return binary("fcmp olt");
                case BinaryOp::Le:
                    return binary("fcmp ole");
                case BinaryOp::Gt:
                    return binary("fcmp ogt");
                case BinaryOp::Ge:
                    return binary("fcmp oge");
                default:
                    return {};
            }
        }
        switch (op.op()) {
            case BinaryOp::Shl:
            case BinaryOp::Shr: {
                const auto bits = resolve(op.lhs()->type()).bit_width();
                const auto width = resolve(op.rhs()->type()).bit_width();
                auto amount = rhs;
                if (width != bits) {
                    amount =
                        instruction(std::format("{} {} {} to {}", width > bits ? "trunc" : "zext",
                                                ir_type(resolve(op.rhs()->type())), rhs, type));
                }
                amount = instruction(std::format("and {} {}, {}", type, amount, bits - 1));
                const auto opcode = op.op() == BinaryOp::Shl                        ? "shl"
                                    : resolve(op.lhs()->type()).is_signed_integer() ? "ashr"
                                                                                    : "lshr";
                return instruction(std::format("{} {} {}, {}", opcode, type, lhs, amount));
            }
            case BinaryOp::Div:
            case BinaryOp::Rem:
                return divide(op.span(), resolve(op.lhs()->type()), lhs, rhs,
                              op.op() == BinaryOp::Rem);
            case BinaryOp::Add:
                return binary("add");
            case BinaryOp::Sub:
                return binary("sub");
            case BinaryOp::Mul:
                return binary("mul");
            case BinaryOp::BitAnd:
                return binary("and");
            case BinaryOp::BitOr:
                return binary("or");
            case BinaryOp::BitXor:
                return binary("xor");
            case BinaryOp::Eq:
                return binary("icmp eq");
            case BinaryOp::Ne:
                return binary("icmp ne");
            case BinaryOp::Lt:
                return binary(resolve(op.lhs()->type()).is_signed_integer() ? "icmp slt"
                                                                            : "icmp ult");
            case BinaryOp::Le:
                return binary(resolve(op.lhs()->type()).is_signed_integer() ? "icmp sle"
                                                                            : "icmp ule");
            case BinaryOp::Gt:
                return binary(resolve(op.lhs()->type()).is_signed_integer() ? "icmp sgt"
                                                                            : "icmp ugt");
            case BinaryOp::Ge:
                return binary(resolve(op.lhs()->type()).is_signed_integer() ? "icmp sge"
                                                                            : "icmp uge");
            default:
                return {};
        }
    }

    void label(const std::string& name) {
        text += name + ":\n";
        terminated = false;
    }

    void jump(const std::string& name) {
        if (!terminated) {
            text += "  br label %" + name + "\n";
            terminated = true;
        }
    }

    struct Cleanup {
        const BlockStmt* body;
        const Local* local;
    };

    std::vector<Cleanup> deferred;

    void manage_local(const Local& local) {
        if (managed(local.type())) {
            deferred.push_back({nullptr, &local});
        }
    }

    // Each exit gets its own cleanup code. Sibling branches retain the same pending actions.
    bool cleanup(std::size_t depth) {
        for (auto i = deferred.size(); i > depth; --i) {
            auto action = deferred[i - 1];
            if (action.local) {
                visit(action.local->type(), locals.at(action.local), Action::Drop);
            } else if (!block(*action.body)) {
                return false;
            }
        }
        return true;
    }

    bool block(const BlockStmt& body, const std::string& loop = {}, std::size_t loop_depth = 0) {
        auto depth = deferred.size();
        for (const auto* stmt : body.stmts()) {
            if (terminated) {
                break;
            }
            switch (stmt->kind()) {
                case StmtKind::Block:
                    if (!block(*cast<BlockStmt>(stmt), loop, loop_depth)) {
                        return false;
                    }
                    break;
                case StmtKind::Let: {
                    const auto& let = *cast<LetStmt>(stmt);
                    if (ir_type(let.local().type()).empty()) {
                        return false;
                    }
                    allocate(let.local());
                    if (let.init()) {
                        const auto value = own(*let.init());
                        if (value.empty()) {
                            return false;
                        }
                        store(let.local(), value);
                    } else if (managed(let.local().type()) ||
                               resolve(let.local().type()).is_optional()) {
                        // Flattened optional chains only assign the result on the present path.
                        store(let.local(), "zeroinitializer");
                    }
                    manage_local(let.local());
                    finish_expression();
                    break;
                }
                case StmtKind::Expr: {
                    const auto* expr = cast<ExprStmt>(stmt)->expr();
                    if (expr->kind() == ExprKind::BuiltinCall) {
                        if (!print(*cast<BuiltinCallExpr>(expr)) && expression(*expr).empty()) {
                            return false;
                        }
                    } else if (expression(*expr).empty()) {
                        return false;
                    }
                    finish_expression();
                    break;
                }
                case StmtKind::Return: {
                    const auto* result = cast<ReturnStmt>(stmt)->value();
                    if (!result) {
                        if (!cleanup(0)) {
                            return false;
                        }
                        text += void_return;
                        terminated = true;
                        break;
                    }
                    const auto value = own(*result);
                    if (value.empty()) {
                        return false;
                    }
                    finish_expression();
                    if (!cleanup(0)) {
                        return false;
                    }
                    if (coroutine) {
                        write_value(ir_type(result->type()), "%output", value);
                        text += void_return;
                    } else {
                        text += "  ret " + ir_type(result->type()) + " " + value + "\n";
                    }
                    terminated = true;
                    break;
                }
                case StmtKind::If: {
                    const auto& branch = *cast<IfStmt>(stmt);
                    const auto condition = expression(*branch.cond());
                    finish_expression();
                    if (condition.empty()) {
                        return false;
                    }
                    const auto id = std::to_string(next++);
                    text +=
                        std::format("  br i1 {}, label %yes{}, label %no{}\n", condition, id, id);
                    label("yes" + id);
                    if (!block(*branch.then_branch(), loop, loop_depth)) {
                        return false;
                    }
                    const bool left_ended = terminated;
                    jump("merge" + id);
                    label("no" + id);
                    if (branch.else_branch() && !block(*branch.else_branch(), loop, loop_depth)) {
                        return false;
                    }
                    if (!left_ended || !terminated) {
                        jump("merge" + id);
                        label("merge" + id);
                    }
                    break;
                }
                case StmtKind::Loop: {
                    const auto& iteration = *cast<LoopStmt>(stmt);
                    const auto id = std::to_string(next++);
                    // Collect only when every possible escaping string is a direct slot.
                    // Aggregates and raw pointers can hide references, so keep those arenas intact.
                    bool collect = !indirect_strings;
                    std::vector<std::string> roots;
                    for (const auto& [local, slot] : locals) {
                        if (resolve(local->type()).is_string()) {
                            roots.push_back(slot);
                        } else if (ir_type(local->type()).contains("ptr")) {
                            collect = false;
                        }
                    }
                    auto start = text.size();
                    auto operations = string_operations;
                    jump("test" + id);
                    label("test" + id);
                    const auto cond = iteration.cond() ? expression(*iteration.cond()) : "true";
                    finish_expression();
                    if (cond.empty()) {
                        return false;
                    }
                    text += std::format("  br i1 {}, label %body{}, label %exit{}\n", cond, id, id);
                    label("body" + id);
                    if (!block(*iteration.body(), id, deferred.size())) {
                        return false;
                    }
                    jump("step" + id);
                    label("step" + id);
                    if (iteration.step() && expression(*iteration.step()).empty()) {
                        return false;
                    }
                    finish_expression();
                    if (collect && (operations != string_operations || !roots.empty())) {
                        runtime = true;
                        declarations.insert("declare i64 @kirx_text_checkpoint()\n");
                        declarations.insert("declare void @kirx_text_mark(ptr)\n");
                        declarations.insert("declare void @kirx_text_collect(i64)\n");
                        text.insert(start,
                                    "  %checkpoint" + id + " = call i64 @kirx_text_checkpoint()\n");
                        std::sort(roots.begin(), roots.end());
                        for (const auto& root : roots) {
                            auto handle = instruction("load ptr, ptr " + root);
                            text += "  call void @kirx_text_mark(ptr " + handle + ")\n";
                        }
                        text += "  call void @kirx_text_collect(i64 %checkpoint" + id + ")\n";
                    }
                    jump("test" + id);
                    label("exit" + id);
                    break;
                }
                case StmtKind::Continue:
                case StmtKind::Break:
                    if (loop.empty() || !cleanup(loop_depth)) {
                        return false;
                    }
                    jump((stmt->kind() == StmtKind::Break ? "exit" : "step") + loop);
                    break;
                case StmtKind::Defer:
                    deferred.push_back({cast<DeferStmt>(stmt)->body(), nullptr});
                    break;
            }
        }
        if (!terminated && !cleanup(depth)) {
            return false;
        }
        deferred.resize(depth);
        return true;
    }

    bool function(Job job) {
        bindings = job.types;
        owner = job.owner;
        auto* lambda = job.lambda;
        auto* fn = job.fn;
        auto params = lambda ? lambda->params() : fn->params();
        auto resultType = lambda ? lambda->type().return_type() : fn->return_type();
        auto* body = lambda ? lambda->body() : fn->body();
        if (!body || (!resultType.is_void() && ir_type(resultType).empty())) {
            return false;
        }
        locals.clear();
        deferred.clear();
        temporaries.clear();
        allocations.clear();
        terminated = false;
        const bool main = job.name == "main";
        void_return = main ? "  ret i32 0\n" : "  ret void\n";
        coroutine = job.async;
        const auto result =
            coroutine || resultType.is_void() ? (main ? "i32" : "void") : ir_type(resultType);
        text += "define " + result + " @" + job.name + "(";
        bool receiver = fn && owner && !fn->is_static();
        bool hidden = lambda || (!owner && !main);
        self = receiver ? "%self" : "";
        if (hidden) {
            text += "ptr %env";
        }
        indirect_strings = lambda || (receiver && ir_type(owner->type()).contains("ptr"));
        if (receiver) {
            text += "ptr %self";
        }
        for (const auto* param : params) {
            if (ir_type(param->type()).empty()) {
                return false;
            }
            if (hidden || receiver || !locals.empty()) {
                text += ", ";
            }
            const auto id = std::format("%p{}", locals.size());
            if (param->is_ref() || param->is_const_ref()) {
                locals.emplace(param, id);
                text += "ptr " + id;
                continue;
            }
            allocate(*param);
            text += ir_type(param->type()) + " " + id;
        }
        text += coroutine ? ", ptr %point, ptr %output) presplitcoroutine {\n" : ") {\n";
        const auto entry = text.size();
        if (main) {
            main_entry = entry;
        }
        if (coroutine) {
            begin_coroutine();
        }
        std::size_t index = 0;
        for (const auto* param : params) {
            if (!param->is_ref() && !param->is_const_ref()) {
                store(*param, std::format("%p{}", index));
                if (sema::Analysis::is_copyable(resolve(param->type()))) {
                    visit(param->type(), locals.at(param), Action::Copy);
                }
                manage_local(*param);
            }
            ++index;
        }
        if (lambda) {
            auto layout = environment(*lambda);
            unsigned i = 0;
            for (auto cap : lambda->captures()) {
                auto ptr = member(layout, "%env", i++);
                locals.emplace(cap.local, cap.by_ref ? instruction("load ptr, ptr " + ptr) : ptr);
            }
            if (lambda->captures_this()) {
                self = member(layout, "%env", i);
                if (owner->is_class()) {
                    self = instruction("load ptr, ptr " + self);
                }
            }
        }
        if (fn && fn->is_constructor() && fn->has_super()) {
            if (auto* base = fn->super_constructor()) {
                auto target = reachable(*base);
                if (target.empty() || base->params().size() != fn->super_args().size()) {
                    return false;
                }
                std::string args;
                for (std::size_t i = 0; i < fn->super_args().size(); ++i) {
                    auto* arg = fn->super_args()[i];
                    auto* param = base->params()[i];
                    bool ref = param->is_ref() || param->is_const_ref();
                    auto v = ref ? address(*arg, param->is_const_ref()) : argument(*arg);
                    if (v.empty()) {
                        return false;
                    }
                    args += ", " + (ref ? "ptr" : ir_type(arg->type())) + " " + v;
                }
                text += "  call void @" + target + "(ptr %self" + args + ")\n";
            } else {
                for (auto init : fn->super_values()) {
                    auto value = own(*init.value);
                    if (value.empty()) {
                        return false;
                    }
                    auto& parent = init.field->owner();
                    auto dest = member(ir_type(parent.type(), true), self,
                                       init.field->index() + (parent.base() != nullptr));
                    visit(init.field->type(), dest, Action::Drop);
                    write_value(ir_type(init.field->type()), dest, value);
                }
            }
        }
        finish_expression();
        if (!block(*body)) {
            return false;
        }
        if (!terminated) {
            if (resultType.is_void()) {
                if (!cleanup(0)) {
                    return false;
                }
                text += void_return;
            } else {
                // Sema rejects reachable fallthrough. A constant-true loop, for
                // example, still has a syntactic exit block in the emitted IR.
                text += "  unreachable\n";
            }
        }
        if (coroutine) {
            end_coroutine();
        }
        text.insert(entry, allocations);
        text += "}\n";
        return true;
    }
};
} // namespace

std::optional<LlvmProgram> generate_llvm(const kir::Module& module,
                                         const source::SourceManager& sources,
                                         ClangVersion clang_major, std::string* reason) {
    if (reason) {
        reason->clear();
    }
    Emitter out{sources, clang_major, reason};
    for (auto* en : module.enums()) {
        out.variants.emplace(en->type().as_enum(), en);
        if (en->is_simple()) {
            out.simple.insert(en->type().as_enum());
        }
    }
    std::vector<const Function*> functions;
    for (auto* record : module.structs()) {
        if (record->is_extern()) {
            out.extern_records.emplace(record->type().as_struct(), record);
            continue;
        }
        out.records.emplace(record->type().as_struct(), record);
        if (record->is_interface()) {
            continue;
        }
        for (auto* method : record->methods()) {
            if (!record->is_generic()) {
                functions.push_back(method);
            }
        }
    }
    for (auto* fn : module.functions()) {
        functions.push_back(fn);
    }
    for (const auto* fn : functions) {
        if (!fn->type_params().empty()) {
            continue;
        }
        out.names.emplace(fn, !fn->owner() && fn->module() == 0 && fn->name() == "main"
                                  ? "main"
                                  : std::format("kirx.{}", out.names.size()));
    }
    // A bundled module may expose hundreds of unrelated native declarations.
    // Only the entry, functions it references, and dynamic dispatch targets
    // become part of this standalone executable.
    const auto entry = std::ranges::find_if(functions, [&](const auto* fn) {
        auto it = out.names.find(fn);
        return it != out.names.end() && it->second == "main";
    });
    if (entry == functions.end() || out.reachable(**entry).empty() || !out.finish_jobs()) {
        return std::nullopt;
    }
    out.finish_ffi_layouts();
    std::string ir = "declare i32 @printf(ptr, ...)\ndeclare i32 @putchar(i32)\n";
    for (const auto& declaration : out.declarations) {
        ir += declaration;
    }
    ir += out.globals;
    ir += out.text;
    return LlvmProgram{std::move(ir), out.runtime, out.files, out.json, out.process, out.threads,
                       out.ffi_source(module)};
}
} // namespace kirx::codegen
