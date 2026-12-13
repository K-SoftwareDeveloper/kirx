#include "codegen/llvm.hpp"

#include "kir/kir.hpp"
#include "source/source_manager.hpp"

#include <bit>
#include <cstdint>
#include <format>
#include <set>
#include <unordered_map>

namespace kirx::codegen {
namespace {
using namespace kir;

std::string scalar(Type type) {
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

struct Emitter {
    explicit Emitter(const source::SourceManager& manager) : sources(manager) {}

    const source::SourceManager& sources;
    std::string globals;
    std::set<std::string> declarations;
    bool runtime = false;
    std::string void_return;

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
            const auto type = scalar(arg.type());
            if (arg.type().is_float()) {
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
        const auto slot = std::format("%slot{}", locals.size());
        allocations += "  " + slot + " = alloca " + scalar(local.type()) + "\n";
        locals.emplace(&local, slot);
    }

    void store(const Local& local, const std::string& value) {
        text +=
            std::format("  store {} {}, ptr {}\n", scalar(local.type()), value, locals.at(&local));
    }

    std::string instruction(const std::string& rhs) {
        const auto id = std::format("%v{}", next++);
        text += std::format("  {} = {}\n", id, rhs);
        return id;
    }

    std::string convert(const ConvertExpr& e) {
        const auto from = e.operand()->type();
        const auto to = e.type();
        const auto src = scalar(from);
        const auto dst = scalar(to);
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
        const auto type = scalar(operand);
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

    std::string expression(const Expr& e) {
        if (e.kind() == ExprKind::BoolConst) {
            return cast<BoolConstExpr>(&e)->value() ? "true" : "false";
        }
        const auto type = scalar(e.type());
        if (type.empty() && !(e.type().is_void() && e.kind() == ExprKind::Call)) {
            return {};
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
        if (e.kind() == ExprKind::LocalRef) {
            const auto it = locals.find(&cast<LocalRefExpr>(&e)->local());
            return it == locals.end() ? std::string{}
                                      : instruction("load " + type + ", ptr " + it->second);
        }
        if (e.kind() == ExprKind::CompoundAssign) {
            const auto* update = cast<CompoundAssignExpr>(&e);
            if (update->target()->kind() != ExprKind::LocalRef) {
                return {};
            }
            BinaryExpr operation{e.span(), e.type(), update->op(), update->target(),
                                 update->value()};
            const AssignExpr assignment{e.span(), update->target(), &operation};
            return expression(assignment);
        }
        if (e.kind() == ExprKind::Assign || e.kind() == ExprKind::IncDec) {
            const auto* inc = e.kind() == ExprKind::IncDec ? cast<IncDecExpr>(&e) : nullptr;
            const auto* target = inc ? inc->target() : cast<AssignExpr>(&e)->target();
            if (target->kind() != ExprKind::LocalRef) {
                return {};
            }
            const auto& local = cast<LocalRefExpr>(target)->local();
            if (!locals.contains(&local)) {
                return {};
            }
            if (inc) {
                const auto old = expression(*target);
                const auto updated =
                    instruction(std::format("{}{} {} {}, {}", e.type().is_float() ? "f" : "",
                                            inc->is_increment() ? "add" : "sub", type, old,
                                            e.type().is_float() ? "1.0" : "1"));
                store(local, updated);
                return inc->is_prefix() ? updated : old;
            }
            const auto value = expression(*cast<AssignExpr>(&e)->value());
            if (!value.empty()) {
                store(local, value);
            }
            return value;
        }
        if (e.kind() == ExprKind::Call) {
            const auto& call = *cast<CallExpr>(&e);
            const auto fn = names.find(&call.callee());
            if (fn == names.end() || !call.order().empty()) {
                return {};
            }
            std::string args;
            for (const auto* arg : call.args()) {
                const auto value = expression(*arg);
                if (value.empty()) {
                    return {};
                }
                if (!args.empty()) {
                    args += ", ";
                }
                args += scalar(arg->type()) + " " + value;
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
        const auto rhs = expression(*op.rhs());
        if (rhs.empty()) {
            return {};
        }
        // No nsw/nuw: release arithmetic wraps.
        const auto binary = [&](std::string_view opcode) {
            return instruction(
                std::format("{} {} {}, {}", opcode, scalar(op.lhs()->type()), lhs, rhs));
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
                                                scalar(op.rhs()->type()), rhs, type));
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

    bool block(const BlockStmt& body, const std::string& loop = {}) {
        for (const auto* stmt : body.stmts()) {
            if (terminated) {
                break;
            }
            switch (stmt->kind()) {
                case StmtKind::Block:
                    if (!block(*cast<BlockStmt>(stmt), loop)) {
                        return false;
                    }
                    break;
                case StmtKind::Let: {
                    const auto& let = *cast<LetStmt>(stmt);
                    if (scalar(let.local().type()).empty()) {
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
                        if (!print(*cast<BuiltinCallExpr>(expr))) {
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
                        text += void_return;
                        terminated = true;
                        break;
                    }
                    const auto value = expression(*result);
                    if (value.empty()) {
                        return false;
                    }
                    text += "  ret " + scalar(result->type()) + " " + value + "\n";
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
                    if (!block(*branch.then_branch(), loop)) {
                        return false;
                    }
                    const bool left_ended = terminated;
                    jump("merge" + id);
                    label("no" + id);
                    if (branch.else_branch() && !block(*branch.else_branch(), loop)) {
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
                    jump("test" + id);
                    label("test" + id);
                    const auto cond = iteration.cond() ? expression(*iteration.cond()) : "true";
                    if (cond.empty()) {
                        return false;
                    }
                    text += std::format("  br i1 {}, label %body{}, label %exit{}\n", cond, id, id);
                    label("body" + id);
                    if (!block(*iteration.body(), id)) {
                        return false;
                    }
                    jump("step" + id);
                    label("step" + id);
                    if (iteration.step() && expression(*iteration.step()).empty()) {
                        return false;
                    }
                    jump("test" + id);
                    label("exit" + id);
                    break;
                }
                case StmtKind::Continue:
                case StmtKind::Break:
                    if (loop.empty()) {
                        return false;
                    }
                    jump((stmt->kind() == StmtKind::Break ? "exit" : "step") + loop);
                    break;
                case StmtKind::Defer:
                    return false;
            }
        }
        return true;
    }

    bool function(const Function& fn) {
        if (!fn.body() || (!fn.return_type().is_void() && scalar(fn.return_type()).empty()) ||
            !fn.type_params().empty()) {
            return false;
        }
        locals.clear();
        allocations.clear();
        terminated = false;
        const bool main = names.at(&fn) == "main";
        void_return = main ? "  ret i32 0\n" : "  ret void\n";
        const auto result =
            fn.return_type().is_void() ? (main ? "i32" : "void") : scalar(fn.return_type());
        text += "define " + result + " @" + names.at(&fn) + "(";
        for (const auto* param : fn.params()) {
            if (param->is_ref() || param->is_const_ref() || scalar(param->type()).empty()) {
                return false;
            }
            if (!locals.empty()) {
                text += ", ";
            }
            const auto id = std::format("%p{}", locals.size());
            allocate(*param);
            text += scalar(param->type()) + " " + id;
        }
        text += ") {\n";
        const auto entry = text.size();
        std::size_t index = 0;
        for (const auto* param : fn.params()) {
            store(*param, std::format("%p{}", index++));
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
    for (const auto* fn : module.functions()) {
        out.names.emplace(fn, fn->module() == 0 && fn->name() == "main"
                                  ? "main"
                                  : std::format("kirx.{}", out.names.size()));
    }
    for (const auto* fn : module.functions()) {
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
