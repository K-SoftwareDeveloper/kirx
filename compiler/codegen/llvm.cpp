#include "codegen/llvm.hpp"

#include "kir/kir.hpp"
#include "source/source_manager.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <format>
#include <set>
#include <unordered_map>
#include <vector>

namespace kirx::codegen {
namespace {
using namespace kir;

struct Emitter {
    explicit Emitter(const source::SourceManager& manager) : sources(manager) {}

    const source::SourceManager& sources;
    std::string globals;
    std::set<std::string> declarations;
    bool runtime = false;
    std::string void_return;

    std::unordered_map<const sema::Struct*, const Struct*> records;

    std::set<const sema::Enum*> simple;

    bool plain(Type t) const { return t.is_enum() && simple.contains(t.as_enum()); }

    std::set<const sema::Struct*> expanding;

    std::string ir_type(Type type) {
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
        if (type.is_pointer() || type.is_string()) {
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
        if (type.is_tuple() || type.is_struct()) {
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
                if (!expanding.insert(it->first).second) {
                    return {};
                }
                for (auto* field : it->second->fields()) {
                    if (!append(field->type())) {
                        expanding.erase(it->first);
                        return {};
                    }
                }
                expanding.erase(it->first);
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

    std::unordered_map<const Field*, std::string> statics;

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
        auto dest = instruction(
            std::format("call ptr @kirx_list_push(ptr {}, {}, i32 {})", slot, size_of(item),
                        item.is_map() || item.is_list() || item.is_set() ? 1 : 0));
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
            "declare ptr @kirx_map_access(ptr, ptr, i32, i32, i64, i32, ptr, i32)\n");
        return instruction(
            std::format("call ptr @kirx_map_access(ptr {}, ptr {}, i32 {}, i32 {}, {}, i32 {}, {})",
                        slot, key, key_tag(map.key()), static_cast<int>(op), size_of(item),
                        nested ? 1 : 0, location(span)));
    }

    std::string map_literal(const ListLiteralExpr& list) {
        auto slot = scratch("ptr");
        write_value("ptr", slot, "null");
        auto entries = list.elements();
        for (std::size_t i = 0; i < entries.size(); i += 2) {
            auto key = expression(*entries[i]);
            auto value = expression(*entries[i + 1]);
            auto dest = map_access(list.type(), slot, key, MapAccess::Upsert, list.span());
            if (value.empty() || dest.empty()) {
                return {};
            }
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
            assigned = expression(*args[2]);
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
            auto value = expression(*element);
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

    std::string collection_builtin(const BuiltinCallExpr& call) {
        auto& object = *call.args().front();
        auto item = object.type().element();
        if (ir_type(object.type()).empty()) {
            return {};
        }
        runtime = true;
        auto slot = address(object, true);
        if (slot.empty()) {
            return {};
        }
        switch (call.builtin()) {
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
                auto value = expression(*call.args()[1]);
                if (value.empty()) {
                    return {};
                }
                list_push(slot, item, value);
                return "void";
            }
            case Builtin::SetClear:
            case Builtin::ListClear:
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
    std::string address(const Expr& e, bool temporary = false) {
        if (e.kind() == ExprKind::Index) {
            return indexed(*cast<IndexExpr>(&e), temporary);
        }
        if (e.kind() == ExprKind::Deref) {
            return expression(*cast<DerefExpr>(&e)->pointer());
        }
        if (e.kind() == ExprKind::StaticField) {
            auto it = statics.find(&cast<StaticFieldExpr>(&e)->field());
            return it == statics.end() ? std::string{} : it->second;
        }
        if (e.kind() == ExprKind::This) {
            return "%self";
        }
        if (e.kind() == ExprKind::LocalRef) {
            auto it = locals.find(&cast<LocalRefExpr>(&e)->local());
            return it == locals.end() ? std::string{} : it->second;
        }
        if (e.kind() == ExprKind::Field || e.kind() == ExprKind::TupleField) {
            const auto* field = e.kind() == ExprKind::Field ? cast<FieldExpr>(&e) : nullptr;
            const auto* object = field ? field->object() : cast<TupleFieldExpr>(&e)->object();
            auto index = field ? field->field().index() : cast<TupleFieldExpr>(&e)->index();
            auto base = address(*object, temporary);
            auto type = ir_type(object->type());
            if (base.empty() || type.empty()) {
                return {};
            }
            auto addr = instruction(
                std::format("getelementptr {}, ptr {}, i32 0, i32 {}", type, base, index));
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
        auto insert = [&](std::size_t index, const Expr& item) {
            auto value = expression(item);
            if (value.empty()) {
                return false;
            }
            result = instruction(std::format("insertvalue {} {}, {} {}, {}", type, result,
                                             ir_type(item.type()), value, index));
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
            auto fields = records.at(e.type().as_struct())->fields();
            std::vector<bool> initialized(fields.size());
            for (auto entry : cast<StructLiteralExpr>(&e)->values()) {
                auto index = entry.field->index();
                if (!insert(index, *entry.value)) {
                    return {};
                }
                initialized[index] = true;
            }
            for (auto* field : fields) {
                if (!initialized[field->index()] && !field->default_value() &&
                    field->type().is_struct()) {
                    StructLiteralExpr nested{e.span(), field->type(), {}};
                    if (!insert(field->index(), nested)) {
                        return {};
                    }
                }
                if (!initialized[field->index()] && field->default_value() &&
                    !insert(field->index(), *field->default_value())) {
                    return {};
                }
            }
        }
        return result;
    }

    static bool collection(Type t) { return t.is_list() || t.is_map() || t.is_set(); }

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
            auto value = expression(*arg);
            if (value.empty() || ir_type(arg->type()).empty()) {
                return {};
            }
            list_push(slot, arg->type(), value);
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
        auto left = op.lhs()->type(), right = op.rhs()->type();
        auto item = (left.is_optional() ? left : right).element();
        auto a = expression(*op.lhs());
        auto b = expression(*op.rhs());
        if (a.empty() || b.empty()) {
            return {};
        }
        auto hasA = left.is_optional() ? extract(left, a, 0) : "true";
        auto hasB = right.is_optional() ? extract(right, b, 0) : "true";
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

    std::string expression(const Expr& e) {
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
            if (call.builtin() == Builtin::OptionalNone && e.type().is_optional() &&
                !ir_type(e.type()).empty()) {
                return "zeroinitializer";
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
            if (e.type().is_map() || e.type().is_list() || e.type().is_set()) {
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
            auto value = expression(*assign.value());
            auto slot = address(*assign.target());
            if (value.empty() || slot.empty()) {
                return {};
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
            auto fn = names.find(&callee);
            auto inputs = method ? method->args() : call->args();
            auto order = method ? method->order() : call->order();
            if (fn == names.end() || inputs.size() != callee.params().size()) {
                return {};
            }
            std::string args;
            if (method && !callee.is_static()) {
                if (!method->object()) {
                    return {};
                }
                auto self = address(*method->object(), true);
                if (self.empty()) {
                    return {};
                }
                args = "ptr " + self;
            }
            // Evaluate in source order, pass in parameter order.
            std::vector<std::string> values(inputs.size());
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                auto j = order.empty() ? i : order[i];
                auto* param = callee.params()[j];
                bool borrowed = param->is_ref() || param->is_const_ref();
                auto value =
                    borrowed ? address(*inputs[j], param->is_const_ref()) : expression(*inputs[j]);
                if (value.empty()) {
                    return {};
                }
                values[j] = (borrowed ? "ptr" : ir_type(param->type())) + " " + value;
            }
            for (auto& value : values) {
                if (!args.empty()) {
                    args += ", ";
                }
                args += value;
            }
            if (e.type().is_void()) {
                text += std::format("  call {} @{}({})\n", fn->second == "main" ? "i32" : "void",
                                    fn->second, args);
                return "void";
            }
            return instruction(std::format("call {} @{}({})", type, fn->second, args));
        }
        if (e.kind() != ExprKind::Binary) {
            return {};
        }
        const auto& op = *cast<BinaryExpr>(&e);
        if (op.lhs()->type().is_optional() || op.rhs()->type().is_optional()) {
            return optional_compare(op);
        }
        if (op.lhs()->type().is_result() ||
            (op.lhs()->type().is_enum() && !plain(op.lhs()->type()))) {
            return {};
        }
        if (op.lhs()->type().is_map() || op.lhs()->type().is_set() || op.lhs()->type().is_list() ||
            op.lhs()->type().is_array() || op.lhs()->type().is_tuple() ||
            op.lhs()->type().is_struct()) {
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
        if (op.lhs()->type().is_string()) {
            if (!op.rhs()->type().is_string()) {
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
        if (op.lhs()->type().is_pointer()) {
            auto element = ir_type(op.lhs()->type().element());
            if (element.empty() || !op.rhs()->type().is_integer() ||
                (op.op() != BinaryOp::Add && op.op() != BinaryOp::Sub)) {
                return {};
            }
            auto offset = offset64(op.rhs()->type(), rhs);
            if (op.op() == BinaryOp::Sub) {
                offset = instruction("sub i64 0, " + offset);
            }
            return instruction(
                std::format("getelementptr {}, ptr {}, i64 {}", element, lhs, offset));
        }
        // No nsw/nuw: release arithmetic wraps.
        const auto binary = [&](std::string_view opcode) {
            return instruction(
                std::format("{} {} {}, {}", opcode, ir_type(op.lhs()->type()), lhs, rhs));
        };
        if (op.lhs()->type().is_float()) {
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
                const auto bits = op.lhs()->type().bit_width();
                const auto width = op.rhs()->type().bit_width();
                auto amount = rhs;
                if (width != bits) {
                    amount =
                        instruction(std::format("{} {} {} to {}", width > bits ? "trunc" : "zext",
                                                ir_type(op.rhs()->type()), rhs, type));
                }
                amount = instruction(std::format("and {} {}, {}", type, amount, bits - 1));
                const auto opcode = op.op() == BinaryOp::Shl               ? "shl"
                                    : op.lhs()->type().is_signed_integer() ? "ashr"
                                                                           : "lshr";
                return instruction(std::format("{} {} {}, {}", opcode, type, lhs, amount));
            }
            case BinaryOp::Div:
            case BinaryOp::Rem:
                return divide(op.span(), op.lhs()->type(), lhs, rhs, op.op() == BinaryOp::Rem);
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
                return binary(op.lhs()->type().is_signed_integer() ? "icmp slt" : "icmp ult");
            case BinaryOp::Le:
                return binary(op.lhs()->type().is_signed_integer() ? "icmp sle" : "icmp ule");
            case BinaryOp::Gt:
                return binary(op.lhs()->type().is_signed_integer() ? "icmp sgt" : "icmp ugt");
            case BinaryOp::Ge:
                return binary(op.lhs()->type().is_signed_integer() ? "icmp sge" : "icmp uge");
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

    std::vector<const BlockStmt*> deferred;

    // Each exit gets its own cleanup code. Sibling branches retain the same pending actions.
    bool cleanup(std::size_t depth) {
        for (auto i = deferred.size(); i > depth; --i) {
            if (!block(*deferred[i - 1])) {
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
                        const auto value = expression(*let.init());
                        if (value.empty()) {
                            return false;
                        }
                        store(let.local(), value);
                    }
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
                    const auto value = expression(*result);
                    if (value.empty()) {
                        return false;
                    }
                    if (!cleanup(0)) {
                        return false;
                    }
                    text += "  ret " + ir_type(result->type()) + " " + value + "\n";
                    terminated = true;
                    break;
                }
                case StmtKind::If: {
                    const auto& branch = *cast<IfStmt>(stmt);
                    const auto condition = expression(*branch.cond());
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
                        if (local->type().is_string()) {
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
                    deferred.push_back(cast<DeferStmt>(stmt)->body());
                    break;
            }
        }
        if (!terminated && !cleanup(depth)) {
            return false;
        }
        deferred.resize(depth);
        return true;
    }

    bool function(const Function& fn) {
        if (!fn.body() || (!fn.return_type().is_void() && ir_type(fn.return_type()).empty()) ||
            !fn.type_params().empty()) {
            return false;
        }
        locals.clear();
        allocations.clear();
        terminated = false;
        const bool main = names.at(&fn) == "main";
        void_return = main ? "  ret i32 0\n" : "  ret void\n";
        const auto result =
            fn.return_type().is_void() ? (main ? "i32" : "void") : ir_type(fn.return_type());
        text += "define " + result + " @" + names.at(&fn) + "(";
        bool receiver = fn.owner() && !fn.is_static();
        indirect_strings = receiver && ir_type(fn.owner()->type()).contains("ptr");
        if (receiver) {
            text += "ptr %self";
        }
        for (const auto* param : fn.params()) {
            if (ir_type(param->type()).empty()) {
                return false;
            }
            if (receiver || !locals.empty()) {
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
        text += ") {\n";
        const auto entry = text.size();
        std::size_t index = 0;
        for (const auto* param : fn.params()) {
            if (!param->is_ref() && !param->is_const_ref()) {
                store(*param, std::format("%p{}", index));
            }
            ++index;
        }
        if (!block(*fn.body()) || (!terminated && !fn.return_type().is_void())) {
            return false;
        }
        if (!terminated) {
            text += void_return;
        }
        text.insert(entry, allocations);
        text += "}\n";
        return true;
    }
};
} // namespace

std::optional<LlvmProgram> generate_llvm(const kir::Module& module,
                                         const source::SourceManager& sources) {
    Emitter out{sources};
    for (auto* en : module.enums()) {
        if (en->is_simple()) {
            out.simple.insert(en->type().as_enum());
        }
    }
    std::vector<const Function*> functions;
    for (auto* record : module.structs()) {
        if (record->is_class() || record->is_interface() || record->is_generic() ||
            record->is_extern()) {
            continue;
        }
        out.records.emplace(record->type().as_struct(), record);
        for (auto* field : record->static_fields()) {
            auto type = out.ir_type(field->type());
            if (!field->type().is_numeric() && type != "i1") {
                return std::nullopt;
            }
            std::string value = "zeroinitializer";
            if (auto* init = field->default_value()) {
                if (init->kind() != ExprKind::IntConst && init->kind() != ExprKind::BoolConst &&
                    init->kind() != ExprKind::FloatConst) {
                    return std::nullopt;
                }
                value = out.expression(*init);
                if (value.empty()) {
                    return std::nullopt;
                }
            }
            auto name = std::format("@static{}", out.statics.size());
            out.statics.emplace(field, name);
            out.globals += std::format("{} = internal global {} {}\n", name, type, value);
        }
        for (auto* method : record->methods()) {
            if (method->is_destructor()) {
                return std::nullopt;
            }
            functions.push_back(method);
        }
    }
    for (auto* fn : module.functions()) {
        functions.push_back(fn);
    }
    for (const auto* fn : functions) {
        out.names.emplace(fn, !fn->owner() && fn->module() == 0 && fn->name() == "main"
                                  ? "main"
                                  : std::format("kirx.{}", out.names.size()));
    }
    for (const auto* fn : functions) {
        if (!out.function(*fn)) {
            return std::nullopt;
        }
    }
    std::string ir = "declare i32 @printf(ptr, ...)\ndeclare i32 @putchar(i32)\n";
    for (const auto& declaration : out.declarations) {
        ir += declaration;
    }
    ir += out.globals;
    ir += out.text;
    return LlvmProgram{std::move(ir), out.runtime};
}
} // namespace kirx::codegen
