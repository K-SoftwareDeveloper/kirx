#include "kir/kir.hpp"

#include <algorithm>
#include <cstdlib>
#include <span>
#include <string_view>
#include <type_traits>

namespace kirx::kir {

// Arena はデストラクタを呼ばないので、すべてのノードが trivially destructible であること。
static_assert(std::is_trivially_destructible_v<Local>);
static_assert(std::is_trivially_destructible_v<IntConstExpr>);
static_assert(std::is_trivially_destructible_v<BoolConstExpr>);
static_assert(std::is_trivially_destructible_v<StringConstExpr>);
static_assert(std::is_trivially_destructible_v<FloatConstExpr>);
static_assert(std::is_trivially_destructible_v<CharConstExpr>);
static_assert(std::is_trivially_destructible_v<ConvertExpr>);
static_assert(std::is_trivially_destructible_v<FieldExpr>);
static_assert(std::is_trivially_destructible_v<StaticFieldExpr>);
static_assert(std::is_trivially_destructible_v<ThisExpr>);
static_assert(std::is_trivially_destructible_v<MethodCallExpr>);
static_assert(std::is_trivially_destructible_v<StructLiteralExpr>);
static_assert(std::is_trivially_destructible_v<NewExpr>);
static_assert(std::is_trivially_destructible_v<ChainExpr>);
static_assert(std::is_trivially_destructible_v<ChainValueExpr>);
static_assert(std::is_trivially_destructible_v<InterpolateExpr>);
static_assert(std::is_trivially_destructible_v<ListLiteralExpr>);
static_assert(std::is_trivially_destructible_v<EnumCaseExpr>);
static_assert(std::is_trivially_destructible_v<CaseTestExpr>);
static_assert(std::is_trivially_destructible_v<CaseFieldExpr>);
static_assert(std::is_trivially_destructible_v<SeqExpr>);
static_assert(std::is_trivially_destructible_v<Enum>);
static_assert(std::is_trivially_destructible_v<IndexExpr>);
static_assert(std::is_trivially_destructible_v<Field>);
static_assert(std::is_trivially_destructible_v<Struct>);
static_assert(std::is_trivially_destructible_v<LocalRefExpr>);
static_assert(std::is_trivially_destructible_v<UnaryExpr>);
static_assert(std::is_trivially_destructible_v<BinaryExpr>);
static_assert(std::is_trivially_destructible_v<IncDecExpr>);
static_assert(std::is_trivially_destructible_v<AssignExpr>);
static_assert(std::is_trivially_destructible_v<CompoundAssignExpr>);
static_assert(std::is_trivially_destructible_v<CallExpr>);
static_assert(std::is_trivially_destructible_v<BuiltinCallExpr>);
static_assert(std::is_trivially_destructible_v<BlockStmt>);
static_assert(std::is_trivially_destructible_v<ExprStmt>);
static_assert(std::is_trivially_destructible_v<LetStmt>);
static_assert(std::is_trivially_destructible_v<IfStmt>);
static_assert(std::is_trivially_destructible_v<LoopStmt>);
static_assert(std::is_trivially_destructible_v<ReturnStmt>);
static_assert(std::is_trivially_destructible_v<BreakStmt>);
static_assert(std::is_trivially_destructible_v<DeferStmt>);
static_assert(std::is_trivially_destructible_v<ContinueStmt>);
static_assert(std::is_trivially_destructible_v<Function>);

std::string_view op_spelling(UnaryOp op) {
    switch (op) {
        case UnaryOp::Neg:
            return "-";
        case UnaryOp::Not:
            return "!";
        case UnaryOp::BitNot:
            return "~";
    }
    std::abort();
}

std::string_view op_spelling(BinaryOp op) {
    switch (op) {
        case BinaryOp::Add:
            return "+";
        case BinaryOp::Sub:
            return "-";
        case BinaryOp::Mul:
            return "*";
        case BinaryOp::Div:
            return "/";
        case BinaryOp::Rem:
            return "%";
        case BinaryOp::Shl:
            return "<<";
        case BinaryOp::Shr:
            return ">>";
        case BinaryOp::BitAnd:
            return "&";
        case BinaryOp::BitOr:
            return "|";
        case BinaryOp::BitXor:
            return "^";
        case BinaryOp::Eq:
            return "==";
        case BinaryOp::Ne:
            return "!=";
        case BinaryOp::Lt:
            return "<";
        case BinaryOp::Le:
            return "<=";
        case BinaryOp::Gt:
            return ">";
        case BinaryOp::Ge:
            return ">=";
        case BinaryOp::LogicalAnd:
            return "&&";
        case BinaryOp::LogicalOr:
            return "||";
    }
    std::abort();
}

bool is_comparison(BinaryOp op) {
    switch (op) {
        case BinaryOp::Eq:
        case BinaryOp::Ne:
        case BinaryOp::Lt:
        case BinaryOp::Le:
        case BinaryOp::Gt:
        case BinaryOp::Ge:
            return true;
        default:
            return false;
    }
}

bool is_logical(BinaryOp op) {
    return op == BinaryOp::LogicalAnd || op == BinaryOp::LogicalOr;
}

bool is_shift(BinaryOp op) {
    return op == BinaryOp::Shl || op == BinaryOp::Shr;
}

std::string_view builtin_name(Builtin builtin) {
    // Builtin が増えたときに書き漏れを警告させるため、switch で書く
    switch (builtin) {
        case Builtin::Println:
            return "println";
        case Builtin::Print:
            return "print";
        case Builtin::Native:
            return "native";
        case Builtin::StringLen:
            return "string.len";
        case Builtin::StringChars:
            return "string.chars";
        case Builtin::StringSplit:
            return "string.split";
        case Builtin::StringContains:
            return "string.contains";
        case Builtin::ListLen:
            return "list.len";
        case Builtin::ListCapacity:
            return "list.capacity";
        case Builtin::ListPush:
            return "list.push";
        case Builtin::ListPop:
            return "list.pop";
        case Builtin::WithSlice:
            return "with_slice";
        case Builtin::WithSpan:
            return "with_span";
        case Builtin::ListReserve:
            return "list.reserve";
        case Builtin::ListSetAllocator:
            return "list.set_allocator";
        case Builtin::ListClear:
            return "list.clear";
        case Builtin::ListClearKeepCapacity:
            return "list.clear_keep_capacity";
        case Builtin::ListContains:
            return "list.contains";
        case Builtin::ListMap:
            return "list.map";
        case Builtin::ListFilter:
            return "list.filter";
        case Builtin::ListReduce:
            return "list.reduce";
        case Builtin::ListSort:
            return "list.sort";
        case Builtin::ListSortBy:
            return "list.sort-by";
        case Builtin::ListFind:
            return "list.find";
        case Builtin::ListAny:
            return "list.any";
        case Builtin::ListAll:
            return "list.all";
        case Builtin::ListZip:
            return "list.zip";
        case Builtin::ListEnumerate:
            return "list.enumerate";
        case Builtin::ListForEach:
            return "list.for-each";
        case Builtin::MapLen:
            return "map.len";
        case Builtin::MapGet:
            return "map.get";
        case Builtin::MapContains:
            return "map.contains";
        case Builtin::MapRemove:
            return "map.remove";
        case Builtin::MapClear:
            return "map.clear";
        case Builtin::MapKeys:
            return "map.keys";
        case Builtin::MapValues:
            return "map.values";
        case Builtin::MapSet:
            return "map.set";
        case Builtin::SetLen:
            return "set.len";
        case Builtin::SetContains:
            return "set.contains";
        case Builtin::SetInsert:
            return "set.insert";
        case Builtin::SetRemove:
            return "set.remove";
        case Builtin::SetClear:
            return "set.clear";
        case Builtin::SetItems:
            return "set.items";
        case Builtin::OptionalNone:
            return "null";
        case Builtin::OptionalWrap:
            return "optional.wrap";
        case Builtin::OptionalHasValue:
            return "optional.has_value";
        case Builtin::OptionalValue:
            return "optional.value";
        case Builtin::OptionalCoalesce:
            return "??";
        case Builtin::WeakLock:
            return "weak.lock";
        case Builtin::Box:
            return "box";
        case Builtin::ResultIsOk:
            return "result.is_ok";
        case Builtin::ResultIsErr:
            return "result.is_err";
        case Builtin::ResultUnwrap:
            return "result.unwrap";
        case Builtin::ResultUnwrapErr:
            return "result.unwrap_err";
        case Builtin::ResultExpect:
            return "result.expect";
        case Builtin::ResultUnwrapOr:
            return "result.unwrap_or";
        case Builtin::OptionalUnwrap:
            return "optional.unwrap";
        case Builtin::OptionalExpect:
            return "optional.expect";
        case Builtin::MutexGet:
            return "mutex.get";
        case Builtin::MutexSet:
            return "mutex.set";
        case Builtin::MutexUpdate:
            return "mutex.update";
        case Builtin::AtomicLoad:
            return "atomic.load";
        case Builtin::AtomicStore:
            return "atomic.store";
        case Builtin::AtomicFetchAdd:
            return "atomic.fetch_add";
        case Builtin::AtomicFetchSub:
            return "atomic.fetch_sub";
        case Builtin::AtomicExchange:
            return "atomic.exchange";
        case Builtin::AtomicCompareExchange:
            return "atomic.compare_exchange";
        case Builtin::ChannelSend:
            return "channel.send";
        case Builtin::ChannelReceive:
            return "channel.receive";
        case Builtin::ChannelClose:
            return "channel.close";
        case Builtin::ScopeAsync:
            return "scope.async";
        case Builtin::HandleAwait:
            return "handle.await";
        case Builtin::ScopeSpawn:
            return "scope.spawn";
        case Builtin::HandleThen:
            return "handle.then";
        case Builtin::HandleJoin:
            return "handle.join";
        case Builtin::HandleReady:
            return "handle.ready";
        case Builtin::ListParMap:
            return "list.par_map";
        case Builtin::ListParFilter:
            return "list.par_filter";
        case Builtin::ListParForEach:
            return "list.par_for_each";
        case Builtin::ListParReduce:
            return "list.par_reduce";
        case Builtin::ListAsPtr:
            return "list.as_ptr";
        case Builtin::ListAsMutPtr:
            return "list.as_mut_ptr";
        case Builtin::PointerReadCString:
            return "pointer.read_c_string";
        case Builtin::MutexNew:
            return "mutex.new";
        case Builtin::AtomicNew:
            return "atomic.new";
        case Builtin::ChannelNew:
            return "channel.new";
        case Builtin::ThreadScope:
            return "thread.scope";
    }
    std::abort();
}

bool builtin_mutates(Builtin builtin) {
    return builtin == Builtin::ListPush || builtin == Builtin::ListPop ||
           builtin == Builtin::WithSpan || builtin == Builtin::ListReserve ||
           builtin == Builtin::ListSetAllocator || builtin == Builtin::ListClear ||
           builtin == Builtin::ListClearKeepCapacity || builtin == Builtin::MapRemove ||
           builtin == Builtin::MapClear || builtin == Builtin::MapSet ||
           builtin == Builtin::SetInsert || builtin == Builtin::SetRemove ||
           builtin == Builtin::SetClear || builtin == Builtin::ListAsMutPtr;
}

CallExpr::CallExpr(source::Span span, const Function& callee, std::span<Expr*> args,
                   std::span<std::uint32_t> order, std::optional<Type> type)
    : Expr(kKind, type.value_or(callee.return_type()), span), callee_(&callee), args_(args),
      order_(order) {}

MethodCallExpr::MethodCallExpr(source::Span span, Expr* object, const Function& method,
                               std::span<Expr*> args, std::span<std::uint32_t> order,
                               std::optional<Type> type)
    : Expr(kKind, type.value_or(method.return_type()), span), object_(object), method_(&method),
      args_(args), order_(order) {}

FieldExpr::FieldExpr(source::Span span, Expr* object, const Field& field, std::optional<Type> type)
    : Expr(kKind, type.value_or(field.type()), span), object_(object), field_(&field) {}

StaticFieldExpr::StaticFieldExpr(source::Span span, const Field& field, Type receiver_type,
                                 Type type)
    : Expr(kKind, type, span), field_(&field), receiver_type_(receiver_type) {}

const Function* Module::find_function(std::string_view name) const {
    const auto it =
        std::ranges::find_if(functions_, [&](const Function* fn) { return fn->name() == name; });
    return it == functions_.end() ? nullptr : *it;
}

} // namespace kirx::kir
