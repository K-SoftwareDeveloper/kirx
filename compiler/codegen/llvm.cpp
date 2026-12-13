#include "codegen/llvm.hpp"

#include "kir/kir.hpp"

#include <format>
#include <unordered_map>

namespace kirx::codegen {
namespace {
using namespace kir;

struct Emitter {
    std::string text;
    std::unordered_map<const Function*, std::string> names;
    std::unordered_map<const Local*, std::string> locals;
    std::size_t next = 0;
    std::string allocations;
    bool terminated = false;

    // Allocate once per invocation, even for locals declared inside loops.
    void allocate(const Local& local) {
        const auto slot = std::format("%slot{}", locals.size());
        allocations += "  " + slot + " = alloca i32\n";
        locals.emplace(&local, slot);
    }

    void store(const Local& local, const std::string& value) {
        text += std::format("  store i32 {}, ptr {}\n", value, locals.at(&local));
    }

    std::string instruction(const std::string& rhs) {
        const auto id = std::format("%v{}", next++);
        text += std::format("  {} = {}\n", id, rhs);
        return id;
    }

    std::string expression(const Expr& e) {
        if (e.kind() == ExprKind::BoolConst) {
            return cast<BoolConstExpr>(&e)->value() ? "true" : "false";
        }
        if (e.type().kind() != sema::TypeKind::I32 &&
            !(e.type().kind() == sema::TypeKind::Bool && e.kind() == ExprKind::Binary &&
              cast<BinaryExpr>(&e)->lhs()->type().kind() == sema::TypeKind::I32)) {
            return {};
        }
        if (e.kind() == ExprKind::IntConst) {
            return std::to_string(cast<IntConstExpr>(&e)->signed_value());
        }
        if (e.kind() == ExprKind::LocalRef) {
            const auto it = locals.find(&cast<LocalRefExpr>(&e)->local());
            return it == locals.end() ? std::string{} : instruction("load i32, ptr " + it->second);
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
                const auto updated = instruction(
                    std::format("{} i32 {}, 1", inc->is_increment() ? "add" : "sub", old));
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
                args += "i32 " + value;
            }
            return instruction(std::format("call i32 @{}({})", fn->second, args));
        }
        if (e.kind() != ExprKind::Binary) {
            return {};
        }
        const auto& op = *cast<BinaryExpr>(&e);
        const auto lhs = expression(*op.lhs());
        const auto rhs = expression(*op.rhs());
        if (lhs.empty() || rhs.empty()) {
            return {};
        }
        // No nsw/nuw: release arithmetic wraps.
        const auto binary = [&](std::string_view opcode) {
            return instruction(std::format("{} i32 {}, {}", opcode, lhs, rhs));
        };
        switch (op.op()) {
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
                return binary("icmp slt");
            case BinaryOp::Le:
                return binary("icmp sle");
            case BinaryOp::Gt:
                return binary("icmp sgt");
            case BinaryOp::Ge:
                return binary("icmp sge");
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
                    if (let.local().type().kind() != sema::TypeKind::I32) {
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
                case StmtKind::Expr:
                    if (expression(*cast<ExprStmt>(stmt)->expr()).empty()) {
                        return false;
                    }
                    break;
                case StmtKind::Return: {
                    const auto* result = cast<ReturnStmt>(stmt)->value();
                    const auto value = result ? expression(*result) : std::string{};
                    if (value.empty()) {
                        return false;
                    }
                    text += "  ret i32 " + value + "\n";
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
        if (!fn.body() || fn.return_type().kind() != sema::TypeKind::I32 ||
            !fn.type_params().empty()) {
            return false;
        }
        locals.clear();
        allocations.clear();
        terminated = false;
        text += "define i32 @" + names.at(&fn) + "(";
        for (const auto* param : fn.params()) {
            if (param->is_ref() || param->is_const_ref() ||
                param->type().kind() != sema::TypeKind::I32) {
                return false;
            }
            if (!locals.empty()) {
                text += ", ";
            }
            const auto id = std::format("%p{}", locals.size());
            allocate(*param);
            text += "i32 " + id;
        }
        text += ") {\n";
        const auto entry = text.size();
        std::size_t index = 0;
        for (const auto* param : fn.params()) {
            store(*param, std::format("%p{}", index++));
        }
        if (!block(*fn.body()) || !terminated) {
            return false;
        }
        text.insert(entry, allocations);
        text += "}\n";
        return true;
    }
};
} // namespace

std::optional<std::string> generate_llvm(const kir::Module& module) {
    Emitter out;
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
    return out.text;
}
} // namespace kirx::codegen
