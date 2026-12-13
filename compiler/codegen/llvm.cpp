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

    std::string instruction(const std::string& rhs) {
        const auto id = std::format("%v{}", next++);
        text += std::format("  {} = {}\n", id, rhs);
        return id;
    }

    std::string expression(const Expr& e) {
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
            return it == locals.end() ? std::string{} : it->second;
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

    // The subset has no updates, so each local can refer directly to its SSA value.
    // A branch must terminate on both paths, avoiding any implicit merge of values.
    bool block(const BlockStmt& body) {
        const auto statements = body.stmts();
        for (const auto* stmt : statements) {
            if (stmt->kind() == StmtKind::Let) {
                const auto& let = *cast<LetStmt>(stmt);
                if (!let.init() || let.local().type().kind() != sema::TypeKind::I32) {
                    return false;
                }
                auto value = expression(*let.init());
                if (value.empty()) {
                    return false;
                }
                locals.emplace(&let.local(), std::move(value));
                continue;
            }
            if (stmt != statements.back()) {
                return false;
            }
            if (stmt->kind() == StmtKind::Return) {
                const auto* result = cast<ReturnStmt>(stmt)->value();
                const auto value = result ? expression(*result) : std::string{};
                text += "  ret i32 " + value + "\n";
                return !value.empty();
            }
            if (stmt->kind() == StmtKind::If) {
                const auto& branch = *cast<IfStmt>(stmt);
                const auto condition = expression(*branch.cond());
                if (!branch.else_branch() || condition.empty()) {
                    return false;
                }
                const auto id = next++;
                text += std::format("  br i1 {}, label %yes{}, label %no{}\nyes{}:\n", condition,
                                    id, id, id);
                if (!block(*branch.then_branch())) {
                    return false;
                }
                text += std::format("no{}:\n", id);
                return block(*branch.else_branch());
            }
            return false;
        }
        return false;
    }

    bool function(const Function& fn) {
        if (!fn.body() || fn.return_type().kind() != sema::TypeKind::I32 ||
            !fn.type_params().empty()) {
            return false;
        }
        locals.clear();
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
            locals.emplace(param, id);
            text += "i32 " + id;
        }
        text += ") {\n";
        if (!block(*fn.body())) {
            return false;
        }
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
