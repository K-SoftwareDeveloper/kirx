#include "ast/arena.hpp"
#include "ast/ast.hpp"
#include "diag/code.hpp"
#include "diag/diagnostic.hpp"
#include "diag/render.hpp"
#include "parser/parser.hpp"
#include "sema/sema.hpp"
#include "sema/type.hpp"
#include "source/source_manager.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_tostring.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using kirx::diag::Code;
using kirx::diag::DiagnosticEngine;
using kirx::sema::BuiltinFunction;
using kirx::sema::Type;
using kirx::sema::TypeKind;
using kirx::sema::Variable;
using kirx::source::SourceManager;

namespace ast = kirx::ast;
namespace sema = kirx::sema;

template <>
struct Catch::StringMaker<Code> {
    static std::string convert(Code code) { return std::string{kirx::diag::code_id(code)}; }
};

template <>
struct Catch::StringMaker<Type> {
    static std::string convert(Type type) { return std::string{type.name()}; }
};

namespace {

// span の i 番目（範囲外ならテストを失敗させる）。
template <typename T>
T& nth(std::span<T> items, std::size_t i) {
    REQUIRE(i < items.size());
    return items.subspan(i).front();
}

// text を構文解析・意味解析した結果。Arena はムーブできないので unique_ptr で持ち回る。
struct Analyzed {
    SourceManager sm;
    ast::Arena arena;
    DiagnosticEngine diags;
    ast::File file;
    sema::Analysis analysis;
    std::string_view text;

    [[nodiscard]] std::vector<Code> codes() const {
        std::vector<Code> result;
        result.reserve(diags.diagnostics().size());
        for (const auto& d : diags.diagnostics()) {
            result.push_back(d.code);
        }
        return result;
    }

    [[nodiscard]] std::string rendered(std::size_t i = 0) const {
        return kirx::diag::render(diags.diagnostics().at(i), sm);
    }

    // i 番目の関数の本体の j 番目の文。
    [[nodiscard]] const ast::Stmt& stmt(std::size_t i, std::size_t j) const {
        const auto* fn = ast::cast<ast::FunctionDecl>(nth(file.decls, i));
        return *nth(fn->body()->stmts(), j);
    }

    [[nodiscard]] Type type_of(const ast::Expr* expr) const {
        REQUIRE(expr != nullptr);
        const std::optional<Type> type = analysis.type_of(*expr);
        REQUIRE(type.has_value());
        return type.value_or(TypeKind::Error);
    }

    // i 番目の関数の j 番目の文（変数の宣言）の初期化式の型。
    [[nodiscard]] Type init_type(std::size_t i, std::size_t j) const {
        return type_of(ast::cast<ast::VarDeclStmt>(&stmt(i, j))->init());
    }
};

// 構文解析（エラーがないこと）と意味解析をする。
std::unique_ptr<Analyzed> analyze(std::string text) {
    auto a = std::make_unique<Analyzed>();
    const auto id = a->sm.add_file("test.kirx", std::move(text));
    REQUIRE(id.has_value());
    const auto& file = a->sm.file(*id);
    a->text = file.text();
    a->file = kirx::parser::parse_file(file, a->arena, a->diags);
    INFO(a->text);
    REQUIRE_FALSE(a->diags.has_errors());
    a->analysis = sema::analyze(a->file, a->diags);
    return a;
}

std::unique_ptr<Analyzed> analyze_ok(std::string text) {
    auto a = analyze(std::move(text));
    std::string rendered;
    for (std::size_t i = 0; i < a->diags.diagnostics().size(); ++i) {
        rendered += a->rendered(i);
    }
    INFO(a->text);
    INFO(rendered);
    REQUIRE(a->codes().empty());
    return a;
}

std::vector<Code> codes(std::string text) {
    return analyze(std::move(text))->codes();
}

// `void main() { body }`
std::string in_main(std::string_view body) {
    return "void main() { " + std::string{body} + " }";
}

std::vector<Code> codes_in_main(std::string_view body) {
    return codes(in_main(body));
}

using Codes = std::vector<Code>;

} // namespace

// ---------------------------------------------------------------------------
// 全体
// ---------------------------------------------------------------------------

TEST_CASE("FizzBuzz とフィボナッチ数", "[sema]") {
    auto a = analyze_ok(R"(
int fib(int n) {
    if (n < 2) {
        return n;
    }
    return fib(n - 1) + fib(n - 2);
}

void main() {
    for (int i = 1; i <= 100; i++) {
        if (i % 15 == 0) {
            println("FizzBuzz");
        } else if (i % 3 == 0) {
            println("Fizz");
        } else if (i % 5 == 0) {
            println("Buzz");
        } else {
            println(i);
        }
    }
    println(fib(10));
}
)");
    const sema::Function* fib = a->analysis.find_function("fib");
    REQUIRE(fib != nullptr);
    CHECK(fib->return_type() == Type{TypeKind::I32});
    REQUIRE(fib->params().size() == 1);
    CHECK(fib->params().front()->type() == Type{TypeKind::I32});
    CHECK(fib->params().front()->is_param());
    CHECK(a->analysis.function_of(fib->decl()) == fib);

    const sema::Function* main_fn = a->analysis.find_function("main");
    REQUIRE(main_fn != nullptr);
    CHECK(main_fn->return_type() == Type{TypeKind::Void});
    CHECK(main_fn->variables().size() == 1); // i
}

TEST_CASE("空のファイル", "[sema]") {
    auto a = analyze_ok("");
    CHECK(a->analysis.functions().empty());
}

TEST_CASE("1 回の意味解析で複数のエラーを報告する", "[sema]") {
    CHECK(codes_in_main("x; bool b = 1; foo y;") ==
          Codes{Code::UndefinedName, Code::TypeMismatch, Code::UnknownType});
}

TEST_CASE("エラーメッセージ", "[sema]") {
    auto a = analyze(in_main("i32 a = 10; i64 b = a;"));
    REQUIRE(a->codes() == Codes{Code::TypeMismatch});
    const std::string r = a->rendered();
    CHECK_THAT(r, ContainsSubstring("error[E0303]"));
    CHECK_THAT(r, ContainsSubstring("`i64` が必要だが、この式の型は `i32`"));
    CHECK_THAT(r, ContainsSubstring("ここで `i64` と決めている"));
}

// ---------------------------------------------------------------------------
// 名前解決
// ---------------------------------------------------------------------------

TEST_CASE("名前は引数・変数・関数を指す", "[sema][name]") {
    auto a = analyze_ok(R"(
int add(int a, int b) { return a + b; }
void main() { int x = add(1, 2); println(x); }
)");
    const sema::Function* add = a->analysis.find_function("add");
    REQUIRE(add != nullptr);

    // return a + b
    const auto* ret = ast::cast<ast::ReturnStmt>(&a->stmt(0, 0));
    const auto* sum = ast::cast<ast::BinaryExpr>(ret->value());
    const auto sym_a = a->analysis.symbol_of(*ast::cast<ast::NameExpr>(sum->lhs()));
    REQUIRE(sym_a.has_value());
    CHECK(sym_a == sema::Symbol{add->params().at(0)});
    const auto sym_b = a->analysis.symbol_of(*ast::cast<ast::NameExpr>(sum->rhs()));
    REQUIRE(sym_b.has_value());
    CHECK(sym_b == sema::Symbol{add->params().at(1)});

    // int x = add(1, 2)
    const auto* decl = ast::cast<ast::VarDeclStmt>(&a->stmt(1, 0));
    const auto* call = ast::cast<ast::CallExpr>(decl->init());
    const auto callee = a->analysis.symbol_of(*ast::cast<ast::NameExpr>(call->callee()));
    REQUIRE(callee.has_value());
    CHECK(callee == sema::Symbol{add});
    CHECK_FALSE(a->analysis.type_of(*call->callee()).has_value());
    CHECK(a->type_of(call) == Type{TypeKind::I32});

    // println(x)
    const Variable* x = a->analysis.variable_of(*decl);
    REQUIRE(x != nullptr);
    CHECK(x->type() == Type{TypeKind::I32});
    CHECK(x->name().name == "x");
    const auto* print = ast::cast<ast::CallExpr>(ast::cast<ast::ExprStmt>(&a->stmt(1, 1))->expr());
    const auto println = a->analysis.symbol_of(*ast::cast<ast::NameExpr>(print->callee()));
    REQUIRE(println.has_value());
    CHECK(println == sema::Symbol{BuiltinFunction::Println});
    const auto arg = a->analysis.symbol_of(*ast::cast<ast::NameExpr>(nth(print->args(), 0)));
    REQUIRE(arg.has_value());
    CHECK(arg == sema::Symbol{x});
    CHECK(a->type_of(print) == Type{TypeKind::Void});
}

TEST_CASE("見つからない名前", "[sema][name]") {
    CHECK(codes_in_main("println(x);") == Codes{Code::UndefinedName});
    CHECK(codes_in_main("foo(1);") == Codes{Code::UndefinedName});
    CHECK(codes_in_main("x = 1;") == Codes{Code::UndefinedName});
    // ブロックを抜けると見えなくなる
    CHECK(codes_in_main("{ int x = 1; } println(x);") == Codes{Code::UndefinedName});
    CHECK(codes_in_main("for (int i = 0; i < 3; i++) {} println(i);") ==
          Codes{Code::UndefinedName});
    // 宣言より前では使えない
    CHECK(codes_in_main("println(x); int x = 1;") == Codes{Code::UndefinedName});
    CHECK(codes_in_main("int x = x;") == Codes{Code::UndefinedName});
}

TEST_CASE("関数は宣言より前から呼べる", "[sema][name]") {
    analyze_ok(R"(
bool is_even(int n) { if (n == 0) { return true; } return is_odd(n - 1); }
bool is_odd(int n) { if (n == 0) { return false; } return is_even(n - 1); }
)");
}

TEST_CASE("同じスコープでの二重の宣言", "[sema][name]") {
    CHECK(codes_in_main("int x = 1; int x = 2;") == Codes{Code::DuplicateDefinition});
    CHECK(codes("void f() {} void f() {}") == Codes{Code::DuplicateDefinition});
    CHECK(codes("void f(int a, int a) {}") == Codes{Code::DuplicateDefinition});
    // C++ と同じく、本体の一番外側は引数と、for の本体の一番外側は初期化部と同じスコープ
    CHECK(codes("void f(int a) { int a = 1; }") == Codes{Code::DuplicateDefinition});
    CHECK(codes_in_main("for (int i = 0; i < 3; i++) { int i = 1; }") ==
          Codes{Code::DuplicateDefinition});

    auto a = analyze(in_main("int x = 1; int x = 2;"));
    CHECK_THAT(a->rendered(), ContainsSubstring("最初の宣言はここ"));
}

TEST_CASE("内側のスコープで外側の名前を隠せる", "[sema][name]") {
    auto a = analyze_ok(in_main("int x = 1; { i64 x = 2; println(x); } { int x = x + 1; }"));
    // { int x = x + 1; } の右辺の x は外側の x
    const auto* outer = a->analysis.variable_of(*ast::cast<ast::VarDeclStmt>(&a->stmt(0, 0)));
    const auto* block = ast::cast<ast::BlockStmt>(&a->stmt(0, 2));
    const auto* inner_decl = ast::cast<ast::VarDeclStmt>(nth(block->stmts(), 0));
    const auto* rhs =
        ast::cast<ast::NameExpr>(ast::cast<ast::BinaryExpr>(inner_decl->init())->lhs());
    CHECK(a->analysis.symbol_of(*rhs) == sema::Symbol{outer});
    CHECK(a->analysis.variable_of(*inner_decl) != outer);

    // 隣どうしのブロックで同じ名前を使える
    analyze_ok(in_main("{ int x = 1; } { bool x = true; }"));
    // ローカル変数で関数の名前を隠せる
    analyze_ok("int f() { return 1; } void main() { int f = f(); println(f); }");
    analyze_ok("void println() {} void main() { println(); }");
}

TEST_CASE("変数の通し番号", "[sema][name]") {
    auto a = analyze_ok("void f(int a, int b) { int x = 1; { int x = 2; } int y = 3; }");
    const sema::Function* f = a->analysis.find_function("f");
    REQUIRE(f != nullptr);
    REQUIRE(f->variables().size() == 5);
    for (std::size_t i = 0; i < f->variables().size(); ++i) {
        CHECK(f->variables().at(i)->index() == i);
        CHECK(&f->variables().at(i)->owner() == f);
    }
    CHECK(f->variables().at(3)->name().name == "x");
    CHECK(f->variables().at(4)->name().name == "y");
}

// ---------------------------------------------------------------------------
// 型
// ---------------------------------------------------------------------------

TEST_CASE("型の名前", "[sema][type]") {
    analyze_ok(in_main("int a = 1; i8 b = 1; i16 c = 1; i32 d = 1; i64 e = 1; isize f = 1;"
                       "uint g = 1; u8 h = 1; u16 i = 1; u32 j = 1; u64 k = 1; usize l = 1;"
                       "bool m = true;"));
    analyze_ok(in_main("int a = 1; i32 b = a; uint c = 1u32;")); // int は i32、uint は u32

    CHECK(codes_in_main("foo x = 1;") == Codes{Code::UnknownType});
    CHECK(codes("foo f() {}") == Codes{Code::UnknownType});
    CHECK(codes("void f(Bar b) {}") == Codes{Code::UnknownType});
    analyze_ok(in_main("f32 a = 1.0; f64 b = 1.0; float c = a; double d = b; char e = 'x';"));
    CHECK(codes_in_main("Mutex s;") == Codes{Code::UnknownType}); // 型引数が要る
    CHECK(codes_in_main("Map s;") == Codes{Code::UnknownType});
    CHECK(codes_in_main("void x;") == Codes{Code::InvalidVoidType});
    CHECK(codes("void f(void x) {}") == Codes{Code::InvalidVoidType});
}

TEST_CASE("浮動小数リテラルの型", "[sema][literal]") {
    CHECK(analyze(in_main("f64 x = 1.5;"))->init_type(0, 0) == Type{TypeKind::F64});
    CHECK(analyze(in_main("f32 x = 1.5;"))->init_type(0, 0) == Type{TypeKind::F32});
    // 期待される型が浮動小数なら、整数リテラルもその型になる
    CHECK(analyze(in_main("f32 x = 2;"))->init_type(0, 0) == Type{TypeKind::F32});
    CHECK(analyze(in_main("f64 x = -2;"))->init_type(0, 0) == Type{TypeKind::F64});
    CHECK(analyze(in_main("f32 x = 2f32;"))->init_type(0, 0) == Type{TypeKind::F32});
    // 期待される型がなければ f64。整数と混ざっても f64
    analyze_ok(in_main("f64 x = 1.5 + 1; f64 y = 2 * 0.5; f32 z = 1.0; f32 w = z * 2;"));
    CHECK(codes_in_main("f32 x = 1e300;") == Codes{Code::FloatOutOfRange});
    analyze_ok(in_main("f64 x = 1e300; f32 y = -3.4e38;"));
    CHECK(codes_in_main("int x = 1.5;") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("f64 a = 1.0; f32 b = a;") == Codes{Code::TypeMismatch});
}

TEST_CASE("浮動小数と char の演算", "[sema][operator]") {
    analyze_ok(in_main("f64 a = 1.0; f64 b = -a + a * a / a - a; bool c = a < b && a != b;"
                       "a += 1; a -= 1.5; a *= 2; a /= 3;"));
    CHECK(codes_in_main("f64 a = 1.0; f64 b = a % 2.0;") ==
          Codes{Code::InvalidOperandType, Code::InvalidOperandType});
    CHECK(codes_in_main("f64 a = 1.0; a %= 2.0;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("f64 a = 1.0; a++;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("f64 a = 1.0; f64 b = a << 1;") == Codes{Code::InvalidOperandType});
    analyze_ok(in_main("char c = 'a'; bool b = c < 'z' && c == 'a';"));
    CHECK(codes_in_main("char c = 'a'; char d = c + 'b';") ==
          Codes{Code::InvalidOperandType, Code::InvalidOperandType});
    CHECK(codes_in_main("char c = 97;") == Codes{Code::TypeMismatch});
}

TEST_CASE("明示的な型変換", "[sema][conversion]") {
    analyze_ok(in_main("i32 a = 1; i64 b = i64(a); u8 c = u8(a); f64 d = f64(a); i32 e = i32(d);"
                       "f32 f = f32(d); char g = char(65); u32 h = u32(g); int i = int(2.5);"
                       "i64 j = i64(a) + 1;"));
    CHECK(analyze(in_main("i64 x = i64(1);"))->init_type(0, 0) == Type{TypeKind::I64});
    // リテラルは変換先の型として範囲を検査する
    CHECK(codes_in_main("u8 x = u8(300);") == Codes{Code::IntegerOutOfRange});
    CHECK(codes_in_main("int x = int(true);") == Codes{Code::InvalidConversion});
    CHECK(codes_in_main("bool x = bool(1);") == Codes{Code::InvalidConversion});
    CHECK(codes_in_main("char x = char(1.5);") == Codes{Code::InvalidConversion});
    CHECK(codes_in_main("f64 x = f64('a');") == Codes{Code::InvalidConversion});
    CHECK(codes_in_main("i64 x = i64();") == Codes{Code::ArgumentCountMismatch});
    CHECK(codes_in_main("i64 x = i64(1, 2);") == Codes{Code::ArgumentCountMismatch});
    // 同じ名前の変数があれば、そちらを指す
    CHECK(codes_in_main("int i64 = 1; int x = i64(2);") == Codes{Code::NotCallable});
}

TEST_CASE("暗黙の型変換はしない", "[sema][type]") {
    CHECK(codes_in_main("i32 a = 10; i64 b = a;") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("u8 a = 1; u16 b = a;") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("i32 a = 1; u32 b = a;") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("bool b = 1;") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("int x = true;") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("i64 x = 1i32;") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("i64 a = 1; i32 b = 2; println(a + b);") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("i64 a = 1; i32 b = 2; bool c = a < b;") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("i64 a = 1; int b; b = a;") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("i64 a = 1; int b = 0; b += a;") == Codes{Code::TypeMismatch});
    CHECK(codes("i64 f() { i32 x = 1; return x; }") == Codes{Code::TypeMismatch});
    CHECK(codes("void f(i64 x) {} void main() { i32 a = 1; f(a); }") == Codes{Code::TypeMismatch});
    CHECK(codes("void f() {} void main() { int x = f(); }") == Codes{Code::TypeMismatch});
}

TEST_CASE("条件は bool", "[sema][type]") {
    CHECK(codes_in_main("int x = 1; if (x) {}") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("while (1) {}") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("for (; 0;) {}") == Codes{Code::TypeMismatch});
    analyze_ok(in_main("int x = 1; if (x != 0) {} while (x > 10) {} for (; false;) {}"));
}

// ---------------------------------------------------------------------------
// 整数リテラルの型
// ---------------------------------------------------------------------------

TEST_CASE("整数リテラルの型は置かれた場所から決まる", "[sema][literal]") {
    auto a = analyze_ok(
        in_main("i64 a = 10; u8 b = 255u8; int c = 1; i64 d = a + 2; i64 e = 3 * a; bool f = 4 < a;"
                "i8 g = -128; u64 h = 18446744073709551615;"));
    CHECK(a->init_type(0, 0) == Type{TypeKind::I64});
    CHECK(a->init_type(0, 1) == Type{TypeKind::U8});
    CHECK(a->init_type(0, 2) == Type{TypeKind::I32});

    const auto* d = ast::cast<ast::BinaryExpr>(ast::cast<ast::VarDeclStmt>(&a->stmt(0, 3))->init());
    CHECK(a->type_of(d->rhs()) == Type{TypeKind::I64});
    const auto* e = ast::cast<ast::BinaryExpr>(ast::cast<ast::VarDeclStmt>(&a->stmt(0, 4))->init());
    CHECK(a->type_of(e->lhs()) == Type{TypeKind::I64});
    const auto* f = ast::cast<ast::BinaryExpr>(ast::cast<ast::VarDeclStmt>(&a->stmt(0, 5))->init());
    CHECK(a->type_of(f->lhs()) == Type{TypeKind::I64});
    CHECK(a->type_of(f) == Type{TypeKind::Bool});

    const auto* g = ast::cast<ast::UnaryExpr>(ast::cast<ast::VarDeclStmt>(&a->stmt(0, 6))->init());
    CHECK(a->type_of(g) == Type{TypeKind::I8});
    CHECK(a->type_of(g->operand()) == Type{TypeKind::I8});
    CHECK(a->init_type(0, 7) == Type{TypeKind::U64});
}

TEST_CASE("整数リテラルの型は引数・戻り値・代入先からも決まる", "[sema][literal]") {
    auto a = analyze_ok(R"(
u8 f(i64 x) { return 200; }
void main() { u8 r = f(5000000000); i64 y; y = 6000000000; y += 7000000000; println(4000000000i64); }
)");
    const auto* ret = ast::cast<ast::ReturnStmt>(&a->stmt(0, 0));
    CHECK(a->type_of(ret->value()) == Type{TypeKind::U8});
    const auto* call =
        ast::cast<ast::CallExpr>(ast::cast<ast::VarDeclStmt>(&a->stmt(1, 0))->init());
    CHECK(a->type_of(nth(call->args(), 0)) == Type{TypeKind::I64});
}

TEST_CASE("期待される型がなければ i32", "[sema][literal]") {
    auto a = analyze_ok(in_main("println(1); println(1 + 2); bool b = 1 < 2;"));
    const auto* call = ast::cast<ast::CallExpr>(ast::cast<ast::ExprStmt>(&a->stmt(0, 0))->expr());
    CHECK(a->type_of(nth(call->args(), 0)) == Type{TypeKind::I32});

    auto r = analyze(in_main("println(3000000000);"));
    REQUIRE(r->codes() == Codes{Code::IntegerOutOfRange});
    CHECK_THAT(r->rendered(), ContainsSubstring("サフィックス"));
}

TEST_CASE("整数リテラルの範囲", "[sema][literal]") {
    analyze_ok(in_main("i8 a = 127; i8 b = -128; i8 c = -(128); u8 d = 0;"
                       "i64 f = -9223372036854775808; u64 g = 0xFFFF_FFFF_FFFF_FFFF;"));
    CHECK(codes_in_main("u8 x = 256;") == Codes{Code::IntegerOutOfRange});
    CHECK(codes_in_main("i8 x = 128;") == Codes{Code::IntegerOutOfRange});
    CHECK(codes_in_main("i8 x = -129;") == Codes{Code::IntegerOutOfRange});
    // 符号なしの型に `-` を使ったことだけを報告する
    CHECK(codes_in_main("u8 x = -1;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("u8 x = -0;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("u8 x = -300;") ==
          Codes{Code::IntegerOutOfRange, Code::InvalidOperandType});
    CHECK(codes_in_main("println(-1u32);") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("int x = 2147483648;") == Codes{Code::IntegerOutOfRange});
    CHECK(codes_in_main("println(300u8);") == Codes{Code::IntegerOutOfRange});
    CHECK(codes_in_main("i64 a = 1; println(a + 9223372036854775808);") ==
          Codes{Code::IntegerOutOfRange});

    auto a = analyze(in_main("u8 x = -1;"));
    CHECK_THAT(a->rendered(), ContainsSubstring("符号付きの整数型と浮動小数型にだけ使える"));
}

// ---------------------------------------------------------------------------
// 演算子
// ---------------------------------------------------------------------------

TEST_CASE("演算子に使える型", "[sema][operator]") {
    analyze_ok(in_main("int a = 1; int b = -a + ~a * 2 / 3 % 4 - (a & 1 | a ^ 2);"
                       "bool c = !(a < b) && a <= b || a > b && a >= b;"
                       "bool d = c == true; bool e = c != d;"
                       "u64 f = 1; f = f << 3; f = f >> a; f <<= 2u8; f >>= a;"));
    CHECK(codes_in_main("u8 a = 1; u8 b = -a;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("bool a = true; bool b = -a;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("int a = 1; bool b = !a;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("bool a = true; bool b = ~a;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("int a = 1; bool b = a && true;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("bool b = true || 1;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("bool a = true; bool b = a < false;") ==
          Codes{Code::InvalidOperandType, Code::InvalidOperandType});
    CHECK(codes_in_main("bool a = true; println(a + 1);") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("int a = 1; bool b = a == true;") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("bool a = true; a += 1;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("bool a = true; a++;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("int a = 1; a <<= true;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main(R"(println("a" + 1);)") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main(R"(println("a" - 1);)") == Codes{Code::InvalidOperandType});
}

TEST_CASE("演算の結果の型", "[sema][operator]") {
    auto a = analyze_ok(in_main("u16 x = 1; u16 y = x << 3i8; bool b = x == 2; int c; c = 1;"
                                "c++; u16 z = (x);"));
    const auto* shl =
        ast::cast<ast::BinaryExpr>(ast::cast<ast::VarDeclStmt>(&a->stmt(0, 1))->init());
    CHECK(a->type_of(shl) == Type{TypeKind::U16});
    CHECK(a->type_of(shl->rhs()) == Type{TypeKind::I8});
    CHECK(a->init_type(0, 2) == Type{TypeKind::Bool});
    CHECK(a->type_of(ast::cast<ast::ExprStmt>(&a->stmt(0, 4))->expr()) == Type{TypeKind::I32});
    CHECK(a->type_of(ast::cast<ast::ExprStmt>(&a->stmt(0, 5))->expr()) == Type{TypeKind::I32});
    CHECK(a->init_type(0, 6) == Type{TypeKind::U16});
}

// ---------------------------------------------------------------------------
// 代入
// ---------------------------------------------------------------------------

TEST_CASE("代入できるのは変数だけ", "[sema][assign]") {
    analyze_ok(in_main("int x; int y = (x = 3); (x) = 4; x += y; ++x; x--;"));
    CHECK(codes_in_main("1 = 2;") == Codes{Code::InvalidAssignmentTarget});
    CHECK(codes_in_main("int x = 1; x + 1 = 2;") == Codes{Code::InvalidAssignmentTarget});
    CHECK(codes_in_main("int x = 1; x++ = 2;") == Codes{Code::InvalidAssignmentTarget});
    CHECK(codes("void f() {} void main() { f = 1; }") == Codes{Code::InvalidAssignmentTarget});
    CHECK(codes_in_main("1++;") == Codes{Code::InvalidAssignmentTarget});
}

TEST_CASE("引数は読み取り専用", "[sema][assign]") {
    CHECK(codes("void f(int a) { a = 1; }") == Codes{Code::AssignToReadOnly});
    CHECK(codes("void f(int a) { a += 1; }") == Codes{Code::AssignToReadOnly});
    CHECK(codes("void f(int a) { a++; }") == Codes{Code::AssignToReadOnly});
    CHECK(codes("void f(int a) { --a; }") == Codes{Code::AssignToReadOnly});
    // 隠した後のローカル変数は書き換えられる
    analyze_ok("void f(int a) { { int a = 1; a = 2; } }");

    auto a = analyze("void f(int a) { a = 1; }");
    CHECK_THAT(a->rendered(), ContainsSubstring("`ref` の付かない引数は読み取り専用"));
}

// ---------------------------------------------------------------------------
// 関数呼び出し
// ---------------------------------------------------------------------------

TEST_CASE("関数呼び出し", "[sema][call]") {
    CHECK(codes("void f(int a, int b) {} void main() { f(1); }") ==
          Codes{Code::ArgumentCountMismatch});
    CHECK(codes("void f() {} void main() { f(1); }") == Codes{Code::ArgumentCountMismatch});
    // 引数の数が違っても、渡した式は調べる
    CHECK(codes("void f() {} void main() { f(x); }") ==
          Codes{Code::ArgumentCountMismatch, Code::UndefinedName});
    CHECK(codes_in_main("int x = 1; x(1);") == Codes{Code::NotCallable});
    CHECK(codes_in_main("(1)(2);") == Codes{Code::NotCallable});
    // 関数は関数型の値として使える（オーバーロードした関数・ジェネリックな関数は使えない）
    CHECK(codes("int f() { return 1; } void main() { int x = f; }") == Codes{Code::TypeMismatch});
    CHECK(codes("int f() { return 1; } int f(int a) { return a; } void main() { auto x = f; }") ==
          Codes{Code::FunctionAsValue});
    CHECK(codes("T f<T>(T a) => a; void main() { auto x = f; }") == Codes{Code::FunctionAsValue});
    CHECK(codes_in_main("println;") == Codes{Code::FunctionAsValue});
    analyze_ok("int f() { return 1; } void main() { int x = (f)(); f(); }");
}

TEST_CASE("println に渡せるのは数値・bool・char・文字列リテラル", "[sema][call]") {
    analyze_ok(
        in_main(R"(println(1); println(1u8); println(-5i64); println("hi"); println(("a"));)"));
    analyze_ok(in_main("println(1.5); println(2f32); println(true); println('x');"));
    CHECK(codes_in_main("println();") == Codes{Code::ArgumentCountMismatch});
    CHECK(codes_in_main("println(1, 2);") == Codes{Code::ArgumentCountMismatch});
    CHECK(codes("void f() {} void main() { println(f()); }") == Codes{Code::InvalidOperandType});
}

// ---------------------------------------------------------------------------
// return / break / continue
// ---------------------------------------------------------------------------

TEST_CASE("return の値", "[sema][return]") {
    analyze_ok("void f() { return; } int g() { return 1; }");
    CHECK(codes("int f() { return; }") == Codes{Code::InvalidReturn});
    CHECK(codes("void f() { return 1; }") == Codes{Code::InvalidReturn});
    CHECK(codes("void f() { return x; }") == Codes{Code::UndefinedName, Code::InvalidReturn});
}

TEST_CASE("値を返さずに終わる関数", "[sema][return]") {
    CHECK(codes("int f() {}") == Codes{Code::MissingReturn});
    CHECK(codes("int f(bool c) { if (c) { return 1; } }") == Codes{Code::MissingReturn});
    CHECK(codes("int f(bool c) { while (c) { return 1; } }") == Codes{Code::MissingReturn});
    CHECK(codes("int f() { while (true) { break; } }") == Codes{Code::MissingReturn});
    analyze_ok("int f(bool c) { if (c) { return 1; } else { return 2; } }");
    analyze_ok(
        "int f(bool c) { if (c) { return 1; } else if (!c) { return 2; } else { return 3; } }");
    analyze_ok("int f() { while (true) {} }");
    analyze_ok("int f() { while ((true)) { continue; } }");
    analyze_ok("int f() { for (;;) {} }");
    analyze_ok("int f(bool c) { while (true) { if (c) { return 1; } } }");
    analyze_ok("int f() { { return 1; } }");
    analyze_ok("void f() {}");
    // 型が決まらなかった戻り値では報告しない
    CHECK(codes("foo f() {}") == Codes{Code::UnknownType});

    auto a = analyze("int f() {}");
    CHECK_THAT(a->rendered(), ContainsSubstring("`return` せずにここに達する"));
}

TEST_CASE("break / continue はループの中だけ", "[sema][return]") {
    CHECK(codes_in_main("break;") == Codes{Code::JumpOutsideLoop});
    CHECK(codes_in_main("if (true) { continue; }") == Codes{Code::JumpOutsideLoop});
    analyze_ok(in_main("while (true) { if (false) { continue; } break; }"
                       "for (int i = 0; i < 3; i++) { if (i == 1) { continue; } break; }"));
}

// ---------------------------------------------------------------------------
// 未初期化の変数
// ---------------------------------------------------------------------------

TEST_CASE("代入する前に読むとエラー", "[sema][init]") {
    CHECK(codes_in_main("int x; println(x);") == Codes{Code::UninitializedVariable});
    CHECK(codes_in_main("int x; x = x + 1;") == Codes{Code::UninitializedVariable});
    CHECK(codes_in_main("int x; x += 1;") == Codes{Code::UninitializedVariable});
    CHECK(codes_in_main("int x; x++;") == Codes{Code::UninitializedVariable});
    CHECK(codes_in_main("int x; int y = x;") == Codes{Code::UninitializedVariable});
    analyze_ok(in_main("int x; x = 1; println(x);"));
    analyze_ok(in_main("int x; int y = (x = 1) + x;"));

    auto a = analyze(in_main("int x; println(x);"));
    CHECK_THAT(a->rendered(), ContainsSubstring("初期値なしで宣言している"));
}

TEST_CASE("同じ変数の未初期化は 1 回だけ報告する", "[sema][init]") {
    CHECK(codes_in_main("int x; println(x); println(x);") == Codes{Code::UninitializedVariable});
    CHECK(codes_in_main("int x; int y; println(x); println(y);") ==
          Codes{Code::UninitializedVariable, Code::UninitializedVariable});
}

TEST_CASE("if の両方の枝で代入したときだけ代入済み", "[sema][init]") {
    analyze_ok("void f(bool c) { int x; if (c) { x = 1; } else { x = 2; } println(x); }");
    analyze_ok("void f(bool c) { int x; if (c) { x = 1; } else if (!c) { x = 2; } else { x = 3; }"
               " println(x); }");
    analyze_ok("void f(bool c) { int x; if (c) { x = 1; } else { return; } println(x); }");
    analyze_ok("void f(bool c) { int x; if (c) { x = 1; println(x); } }");
    CHECK(codes("void f(bool c) { int x; if (c) { x = 1; } println(x); }") ==
          Codes{Code::UninitializedVariable});
    CHECK(codes("void f(bool c) { int x; if (c) { x = 1; } else {} println(x); }") ==
          Codes{Code::UninitializedVariable});
    CHECK(
        codes("void f(bool c) { int x; if (c) { x = 1; } else if (!c) { x = 2; } println(x); }") ==
        Codes{Code::UninitializedVariable});
}

TEST_CASE("ループの中での代入は、ループの後では代入済みとみなさない", "[sema][init]") {
    CHECK(codes("void f(bool c) { int x; while (c) { x = 1; } println(x); }") ==
          Codes{Code::UninitializedVariable});
    CHECK(codes("void f(int n) { int x; for (int i = 0; i < n; i++) { x = i; } println(x); }") ==
          Codes{Code::UninitializedVariable});
    // 前の周回の代入は、次の周回の始めでは代入済みとみなさない
    CHECK(codes("void f(bool c) { int x; while (c) { println(x); x = 1; } }") ==
          Codes{Code::UninitializedVariable});
    // 条件の中の代入は、ループの後でも代入済み
    analyze_ok("void f() { int x; while ((x = 1) < 0) {} println(x); }");
    // 無限ループは break でしか抜けない
    analyze_ok("void f() { int x; while (true) { x = 1; break; } println(x); }");
    analyze_ok("void f() { int x; for (;;) { x = 1; break; } println(x); }");
    analyze_ok("void f(bool c) { int x; while (true) { if (c) { x = 1; break; } } println(x); }");
    CHECK(
        codes("void f(bool c) { int x; while (true) { if (c) { break; } x = 1; } println(x); }") ==
        Codes{Code::UninitializedVariable});
    // for の更新部は、本体の終わりと continue の合流から続く
    analyze_ok("void f() { int x; for (int i = 0; i < 3; x) { x = 1; } }");
    CHECK(codes("void f(bool c) { int x; for (int i = 0; i < 3; x) { if (c) { continue; } x = 1; } "
                "}") == Codes{Code::UninitializedVariable});
    // ループの中で宣言した変数は、周回ごとに未初期化に戻る
    CHECK(codes("void f(bool c) { while (c) { int x; if (c) { x = 1; } println(x); } }") ==
          Codes{Code::UninitializedVariable});
}

TEST_CASE("&& / || の右辺での代入は後に残さない", "[sema][init]") {
    CHECK(codes("void f(bool c) { int x; bool b = c && (x = 1) == 1; println(x); }") ==
          Codes{Code::UninitializedVariable});
    CHECK(codes("void f(bool c) { int x; bool b = c || (x = 1) == 1; println(x); }") ==
          Codes{Code::UninitializedVariable});
    analyze_ok("void f(bool c) { int x; bool b = (x = 1) == 1 && c; println(x); }");
    analyze_ok("void f(bool c) { int x; bool b = c && (x = 1) == x; }");
}

TEST_CASE("到達できないコードでは未初期化のエラーを出さない", "[sema][init]") {
    analyze_ok("void f() { int x; return; println(x); }");
    analyze_ok("void f() { while (true) { int x; break; println(x); } }");
    analyze_ok("void f() { return; int x; println(x); }");
}

// ---------------------------------------------------------------------------
// エラーの後の扱い
// ---------------------------------------------------------------------------

TEST_CASE("同じ原因のエラーを重ねて出さない", "[sema][recovery]") {
    CHECK(codes_in_main("i64 x = y + 1;") == Codes{Code::UndefinedName});
    CHECK(codes_in_main("foo y = 1; println(y + 1); y = true;") == Codes{Code::UnknownType});
    CHECK(codes_in_main("int x = 1; i64 y = -(x + true);") == Codes{Code::InvalidOperandType});
    CHECK(codes("foo f() { return 1; } void main() { int x = f(); }") == Codes{Code::UnknownType});
    CHECK(codes("void f(foo a) {} void main() { f(1); }") == Codes{Code::UnknownType});
    CHECK(codes_in_main("if (y) {}") == Codes{Code::UndefinedName});
    // 二重に宣言した関数も、本体は調べる
    CHECK(codes("void f() {} void f() { x; }") ==
          Codes{Code::DuplicateDefinition, Code::UndefinedName});
}

TEST_CASE("構文エラーのある AST でも止まらずに終わる", "[sema][recovery]") {
    const std::string text = R"(
int fib(int n) {
    if (n < 2) { return n; }
    return fib(n - 1) + fib(n - 2);
}
void main() {
    int x;
    for (int i = 1; i <= 100; i++) {
        if (i % 15 == 0) { println("FizzBuzz"); } else { x = i; println(x); }
    }
    while (true) { break; }
}
)";
    // ソースを途中で切ったものすべてを解析してみる（異常終了がないこと）
    for (std::size_t len = 0; len <= text.size(); ++len) {
        SourceManager sm;
        const auto id = sm.add_file("test.kirx", text.substr(0, len));
        REQUIRE(id.has_value());
        ast::Arena arena;
        DiagnosticEngine diags;
        const ast::File file = kirx::parser::parse_file(sm.file(*id), arena, diags);
        const sema::Analysis analysis = sema::analyze(file, diags);
        CHECK(analysis.functions().size() <= 2);
    }
}

TEST_CASE("const 変数には再代入できない", "[sema][const]") {
    analyze_ok(in_main("const int x = 1; int y = x + 1; const i64 z = i64(y);"));
    CHECK(codes_in_main("const int x = 1; x = 2;") == Codes{Code::AssignToReadOnly});
    CHECK(codes_in_main("const int x = 1; x += 2;") == Codes{Code::AssignToReadOnly});
    CHECK(codes_in_main("const int x = 1; x++;") == Codes{Code::AssignToReadOnly});
    CHECK(codes_in_main("const int x = 1; --x;") == Codes{Code::AssignToReadOnly});
    CHECK(codes_in_main("const int x;") == Codes{Code::ConstWithoutInitializer});
    // 内側のスコープで隠した変数は別もの
    analyze_ok(in_main("const int x = 1; { int x = 2; x = 3; }"));

    auto a = analyze(in_main("const int x = 1; x = 2;"));
    CHECK_THAT(a->rendered(), ContainsSubstring("const 変数 `x` は書き換えられない"));
}

// ---------------------------------------------------------------------------
// struct
// ---------------------------------------------------------------------------

namespace {

constexpr std::string_view kVec2 = R"(
struct Vec2 {
    f64 x = 0.0;
    f64 y = 0.0;
    static int count = 0;
    f64 len2() const { return x * x + y * y; }
    void scale(f64 s) { x *= s; this.y *= s; count++; }
    static Vec2 zero() { return Vec2{}; }
    Vec2 operator+(Vec2 o) const { return Vec2{x + o.x, y + o.y}; }
    Vec2 operator*(f64 s) const { return Vec2{x * s, y * s}; }
    Vec2 operator-() const { return Vec2{-x, -y}; }
    bool operator==(Vec2 o) const { return x == o.x && y == o.y; }
};
)";

std::string with_vec2(std::string_view body) {
    return std::string{kVec2} + "void main() { " + std::string{body} + " }";
}

} // namespace

TEST_CASE("struct のフィールドとメソッド", "[sema][struct]") {
    analyze_ok(with_vec2("Vec2 v = Vec2{1.0, 2.0}; f64 a = v.x + v.len2(); v.scale(2.0);"
                         "v.x = 3; Vec2 w = Vec2{y: 1}; Vec2 z = Vec2.zero(); int c = Vec2.count;"
                         "Vec2.count = 3; Vec2 s = v + w * 2.0; Vec2 n = -v; bool e = v == w;"
                         "v += w; Vec2 u; u = v;"));
    const auto a = analyze(with_vec2("Vec2 v = Vec2{};"));
    const sema::Struct& st = *a->analysis.structs().front();
    CHECK(st.name() == "Vec2");
    CHECK(st.fields().size() == 2);
    CHECK(st.static_fields().size() == 1);
    CHECK(st.methods().size() == 7);
    CHECK(st.type().name() == "Vec2");
    CHECK(st.type().as_struct() == &st);
    CHECK(st.find_operator(ast::OverloadableOp::Sub, 0) != nullptr);
    CHECK(st.find_operator(ast::OverloadableOp::Sub, 1) == nullptr);
}

TEST_CASE("struct のリテラル", "[sema][struct]") {
    const std::string decl = "struct P { int x; int y = 5; } ";
    const auto ok = [&](std::string_view body) {
        analyze_ok(decl + "void main() { " + std::string{body} + " }");
    };
    const auto errs = [&](std::string_view body) {
        return codes(decl + "void main() { " + std::string{body} + " }");
    };
    ok("P a = P{1}; P b = P{1, 2}; P c = P{x: 1}; P d = P{y: 2, x: 1};");
    CHECK(errs("P a = P{};") == Codes{Code::InvalidStructLiteral});
    CHECK(errs("P a = P{y: 1};") == Codes{Code::InvalidStructLiteral});
    CHECK(errs("P a = P{1, 2, 3};") == Codes{Code::InvalidStructLiteral});
    CHECK(errs("P a = P{x: 1, x: 2};") == Codes{Code::InvalidStructLiteral});
    CHECK(errs("P a = P{1, y: 2};") == Codes{Code::InvalidStructLiteral});
    CHECK(errs("P a = P{x: 1, z: 2};") == Codes{Code::NoSuchMember});
    CHECK(errs("P a = P{x: true};") == Codes{Code::TypeMismatch});
    CHECK(errs("P a = Q{x: 1};") == Codes{Code::UnknownType});
}

TEST_CASE("const メソッドと読み取り専用の値", "[sema][struct][const]") {
    CHECK(codes(with_vec2("const Vec2 v = Vec2{}; v.scale(2.0);")) ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes(with_vec2("const Vec2 v = Vec2{}; v.x = 1;")) == Codes{Code::AssignToReadOnly});
    analyze_ok(with_vec2("const Vec2 v = Vec2{}; f64 a = v.len2(); Vec2 w = v + v;"));
    CHECK(codes(std::string{kVec2} + "void f(Vec2 p) { p.x = 1; } void main() {}") ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes(std::string{kVec2} + "void f(Vec2 p) { p.scale(1.0); } void main() {}") ==
          Codes{Code::AssignToReadOnly});
    // 一時的な値に対しては、書き換えるメソッドも呼べる
    analyze_ok(with_vec2("Vec2.zero().scale(2.0);"));
    CHECK(codes(with_vec2("Vec2.zero().x = 1;")) == Codes{Code::InvalidAssignmentTarget});

    CHECK(codes("struct C { int n = 0; int get() const { n = 1; return n; } } void main() {}") ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes("struct C { int n = 0; void inc() { n++; } void f() const { inc(); } }"
                "void main() {}") == Codes{Code::AssignToReadOnly});
    CHECK(codes("struct C { int n = 0; void f() const { this.n = 1; } } void main() {}") ==
          Codes{Code::AssignToReadOnly});
    // static フィールドは const メソッドの中でも書き換えられる
    analyze_ok("struct C { static int k = 0; void f() const { k = 1; } } void main() {}");
}

TEST_CASE("static メンバ", "[sema][struct]") {
    CHECK(codes(with_vec2("f64 a = Vec2.x;")) == Codes{Code::StaticMemberMismatch});
    CHECK(codes(with_vec2("Vec2 v = Vec2{}; int c = v.count;")) ==
          Codes{Code::StaticMemberMismatch});
    CHECK(codes(with_vec2("Vec2 v = Vec2{}; Vec2 z = v.zero();")) ==
          Codes{Code::StaticMemberMismatch});
    CHECK(codes(with_vec2("Vec2.scale(1.0);")) == Codes{Code::StaticMemberMismatch});
    CHECK(codes("struct C { int n = 0; static void f() { n = 1; } } void main() {}") ==
          Codes{Code::ThisOutsideMethod});
    CHECK(codes("struct C { static void f() { C c = this; } } void main() {}") ==
          Codes{Code::ThisOutsideMethod});
    CHECK(codes("void main() { int x = this; }") == Codes{Code::ThisOutsideMethod});
    CHECK(codes("struct C { static int k; } void main() {}") ==
          Codes{Code::MissingStaticInitializer});
}

TEST_CASE("struct の宣言のエラー", "[sema][struct]") {
    CHECK(codes("struct A { B b; } struct B { A a; } void main() {}") ==
          Codes{Code::RecursiveStruct});
    CHECK(codes("struct A { int x; int x; } void main() {}") == Codes{Code::DuplicateDefinition});
    CHECK(codes("struct A { int x; void x() {} } void main() {}") ==
          Codes{Code::DuplicateDefinition});
    CHECK(codes("struct A {} struct A {} void main() {}") == Codes{Code::DuplicateDefinition});
    CHECK(codes("struct A { int operator+(A a, A b) const { return 1; } } void main() {}") ==
          Codes{Code::InvalidOperatorDecl});
    CHECK(codes("struct A { int operator<(A a) const { return 1; } } void main() {}") ==
          Codes{Code::InvalidOperatorDecl});
    CHECK(codes("struct A { static A operator+(A a) { return a; } } void main() {}") ==
          Codes{Code::InvalidOperatorDecl});
    CHECK(codes("int f() const { return 1; } void main() {}") == Codes{Code::InvalidModifier});
    CHECK(codes("struct A { int x = true; } void main() {}") == Codes{Code::TypeMismatch});
    CHECK(codes("struct A { void x; } void main() {}") == Codes{Code::InvalidVoidType});
}

TEST_CASE("struct の値の使い方のエラー", "[sema][struct]") {
    CHECK(codes(with_vec2("Vec2 v = Vec2{}; f64 a = v.z;")) == Codes{Code::NoSuchMember});
    CHECK(codes(with_vec2("int a = 1; int b = a.x;")) == Codes{Code::NoSuchMember});
    CHECK(codes(with_vec2("Vec2 v = Vec2{}; f64 a = v.len2;")) == Codes{Code::FunctionAsValue});
    CHECK(codes(with_vec2("Vec2 v = Vec2{}; v.x();")) == Codes{Code::NotCallable});
    CHECK(codes(with_vec2("Vec2 v = Vec2(1.0, 2.0);")) == Codes{Code::NotCallable});
    CHECK(codes(with_vec2("Vec2 v = Vec2;")) == Codes{Code::TypeAsValue});
    CHECK(codes(with_vec2("Vec2 v = Vec2{}; Vec2 w = v - v;")) == Codes{Code::InvalidOperandType});
    CHECK(codes(with_vec2("Vec2 v = Vec2{}; bool b = v < v;")) == Codes{Code::InvalidOperandType});
    CHECK(codes(with_vec2("Vec2 v = Vec2{}; Vec2 w = v + 1.0;")) == Codes{Code::TypeMismatch});
    CHECK(codes(with_vec2("Vec2 v = Vec2{}; println(v);")) == Codes{Code::InvalidOperandType});
    CHECK(codes(with_vec2("Vec2 v; f64 a = v.x;")) == Codes{Code::UninitializedVariable});
}

// ---------------------------------------------------------------------------
// 関数: `=>`、デフォルト引数、名前付き引数、オーバーロード

TEST_CASE("`=>` の本体は return 文として調べる", "[sema][function]") {
    analyze_ok("int sq(int x) => x * x; void show(int x) => println(x); void main() {}");
    CHECK(codes("int f() => true; void main() {}") == Codes{Code::TypeMismatch});
}

TEST_CASE("デフォルト引数と名前付き引数", "[sema][function]") {
    const std::string g = "int g(int a, int b = 2, bool c = false) => a + b; ";
    analyze_ok(g + "void main() { g(1); g(1, 3); g(1, c: true); g(c: true, a: 1); }");
    CHECK(codes(g + "void main() { g(1, b: 2, 3); }") == Codes{Code::InvalidNamedArgument});
    CHECK(codes(g + "void main() { g(1, d: 2); }") == Codes{Code::InvalidNamedArgument});
    CHECK(codes(g + "void main() { g(1, a: 2); }") == Codes{Code::InvalidNamedArgument});
    CHECK(codes(g + "void main() { g(b: 2); }") == Codes{Code::ArgumentCountMismatch});
    CHECK(codes(g + "void main() { g(1, 2, true, 4); }") == Codes{Code::ArgumentCountMismatch});
    CHECK(codes(g + "void main() { g(1, c: 2); }") == Codes{Code::TypeMismatch});
    CHECK(codes("void main() { println(x: 1); }") == Codes{Code::InvalidNamedArgument});
    CHECK(codes("void main() { i64 a = i64(x: 1); }") == Codes{Code::InvalidNamedArgument});
}

TEST_CASE("デフォルト引数の宣言のエラー", "[sema][function]") {
    CHECK(codes("int f(int a = 1, int b) => a; void main() {}") ==
          Codes{Code::InvalidDefaultParam});
    CHECK(codes("int f(int a = true) => a; void main() {}") == Codes{Code::TypeMismatch});
    CHECK(codes("int f(int a, int b = a) => a; void main() {}") == Codes{Code::UndefinedName});
    CHECK(codes("struct A { A operator+(A o = A{}) const => o; } void main() {}") ==
          Codes{Code::InvalidDefaultParam});
}

TEST_CASE("関数のオーバーロード", "[sema][function]") {
    const std::string d =
        "int d(int x) => 1; int d(i64 x) => 2; int d(f64 x) => 3; int d(int a, int b) => 4; ";
    analyze_ok(d + "void main() { d(1); d(10000000000); d(2.5); d(1, 2); i64 v = 1; d(v); }");
    CHECK(codes(d + "void main() { d(true); }") == Codes{Code::NoMatchingOverload});
    CHECK(codes(d + "void main() { d(1, 2, 3); }") == Codes{Code::NoMatchingOverload});
    CHECK(codes("int n(i64 x) => 1; int n(u8 x) => 2; void main() { n(1); }") ==
          Codes{Code::AmbiguousCall});
    CHECK(codes("int n(int x) => 1; int n(int y) => 2; void main() {}") ==
          Codes{Code::DuplicateDefinition});
    CHECK(codes("void main() {} void main(int x) {}") == Codes{Code::DuplicateDefinition});
    analyze_ok("struct C { int n = 0; void add(int by = 1) { n += by; } void add(f64 by) {} } "
               "void main() { C c = C{}; c.add(); c.add(by: 2); c.add(1.5); }");
}

// ---------------------------------------------------------------------------
// ref 引数

TEST_CASE("ref 引数", "[sema][ref]") {
    const std::string inc = "void inc(ref int x) { x++; } ";
    analyze_ok(inc + "void main() { int n = 1; inc(ref n); inc(ref (n)); }");
    analyze_ok("struct P { int x = 0; void bump() { inc(ref x); } } " + inc + "void main() {}");
    analyze_ok("void f(ref int x) { x = 1; } void main() {}");
    CHECK(codes(inc + "void main() { int n = 1; inc(n); }") == Codes{Code::InvalidRefArgument});
    CHECK(codes(inc + "void main() { inc(ref 1); }") == Codes{Code::InvalidRefArgument});
    CHECK(codes("void g(int x) {} void main() { int n = 1; g(ref n); }") ==
          Codes{Code::InvalidRefArgument});
    CHECK(codes(inc + "void main() { const int n = 1; inc(ref n); }") ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes(inc + "void f(int n) { inc(ref n); } void main() {}") ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes(inc + "void main() { i64 n = 1; inc(ref n); }") == Codes{Code::TypeMismatch});
    CHECK(codes(inc + "void main() { int n; inc(ref n); }") == Codes{Code::UninitializedVariable});
    CHECK(codes("struct P { int x = 0; int get() const { inc(ref x); return x; } } " + inc +
                "void main() {}") == Codes{Code::AssignToReadOnly});
    CHECK(codes("void f(ref int x = 1) {} void main() {}") == Codes{Code::InvalidDefaultParam});
    CHECK(codes("struct A { A operator+(ref A o) const => o; } void main() {}") ==
          Codes{Code::InvalidOperatorDecl});
}

TEST_CASE("ref の有無でオーバーロードを選ぶ", "[sema][ref]") {
    analyze_ok("int f(ref int x) => 1; int f(i64 x) => 2; "
               "void main() { int n = 1; f(ref n); f(1i64); }");
}

// ---------------------------------------------------------------------------
// string

TEST_CASE("string の値", "[sema][string]") {
    analyze_ok(R"(string f(string s) => s + "!"; void main() { string a = "x"; a += f(a);
                  bool b = a == "x!" || a < "y"; int n = a.len; println(a); })");
    CHECK(codes_in_main(R"(string s = "a"; s -= "b";)") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main(R"(string s = 1;)") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main(R"(string s = "a"; s.len = 2;)") == Codes{Code::AssignToReadOnly});
    CHECK(codes_in_main(R"(string s = "a"; int n = s.len();)") == Codes{Code::NotCallable});
    CHECK(codes_in_main(R"(string s = "a"; int n = s.size;)") == Codes{Code::NoSuchMember});
    CHECK(codes_in_main(R"(bool b = "a" == 1;)") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main(R"(string s = string(1);)") == Codes{Code::InvalidConversion});
}

// ---------------------------------------------------------------------------
// 文字列補間

TEST_CASE("文字列補間", "[sema][string]") {
    analyze_ok(
        R"(void main() { int n = 1; f64 pi = 3.14; string s = "{n} {pi:.2} {n:>4} {'a'} {true}"; })");
    CHECK(codes("struct P { int x = 0; } void main() { P p = P{}; string s = \"{p}\"; }") ==
          Codes{Code::InvalidInterpolation});
    CHECK(codes_in_main(R"(int n = 1; string s = "{n:.2}";)") == Codes{Code::InvalidFormatSpec});
    CHECK(codes_in_main(R"(f64 x = 1.0; string s = "{x:x}";)") == Codes{Code::InvalidFormatSpec});
    CHECK(codes_in_main(R"(string t = "a"; string s = "{t:+}";)") ==
          Codes{Code::InvalidFormatSpec});
    CHECK(codes_in_main(R"(int n = 1; string s = "{n:>9999}";)") == Codes{Code::InvalidFormatSpec});
    CHECK(codes_in_main(R"(int n = 1; string s = "{n:zz}";)") == Codes{Code::InvalidFormatSpec});
    CHECK(codes_in_main(R"(string s = "{undefined_name}";)") == Codes{Code::UndefinedName});
}

// ---------------------------------------------------------------------------
// List

TEST_CASE("List の値", "[sema][list]") {
    analyze_ok(R"(int f(List<int> xs) => xs[0]; void main() {
        List<int> xs = [1, 2]; xs[0] = 3; xs[1] += 1; xs.push(4); int n = xs.pop() + xs.len;
        List<List<i64>> g = [[1], []]; g[1].push(2); bool b = xs.contains(1);
        List<string> w = "a b".split(" "); u8 i = 1; int y = xs[i]; f([]); })");
    CHECK(codes_in_main("List<int> xs = [];") == Codes{});
    CHECK(codes_in_main("List<int> xs = [true];") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("List<int> xs = [1, 2]; int y = xs[true];") ==
          Codes{Code::InvalidOperandType});
    CHECK(codes_in_main(R"(string s = "a"; char c = s[0];)") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("int a = 1; int b = a[0];") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("List<void> xs;") == Codes{Code::InvalidVoidType});
    CHECK(codes_in_main("List<int, int> xs;") == Codes{Code::UnknownType});
    CHECK(codes_in_main("Foo<int> xs;") == Codes{Code::UnknownType});
}

TEST_CASE("List の型を決められないときと書き換えのエラー", "[sema][list]") {
    CHECK(codes_in_main("List<int> xs = [1]; xs = [];") == Codes{});
    CHECK(codes("void main() { auto_xs(); } void auto_xs() { [].len; }") ==
          Codes{Code::CannotInferType});
    CHECK(codes("void f(List<int> xs) { xs[0] = 1; } void main() {}") ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes("void f(List<int> xs) { xs.push(1); } void main() {}") ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes("List<int> g() => [1]; void main() { g()[0] = 2; }") ==
          Codes{Code::InvalidAssignmentTarget});
    CHECK(
        codes("void inc(ref int x) { x++; } void main() { List<int> xs = [1]; inc(ref xs[0]); }") ==
        Codes{Code::InvalidRefArgument});
    CHECK(codes_in_main("List<int> xs = [1]; xs.len = 2;") == Codes{Code::AssignToReadOnly});
    CHECK(codes_in_main("List<int> xs = [1]; int n = xs.push;") == Codes{Code::FunctionAsValue});
    CHECK(codes_in_main("List<int> xs = [1]; xs.push(true);") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("List<int> xs = [1]; xs.push();") == Codes{Code::ArgumentCountMismatch});
    CHECK(codes("struct P { int x = 0; } void main() { List<P> ps = [P{}]; bool b = "
                "ps.contains(P{}); }") == Codes{Code::InvalidOperandType});
}

TEST_CASE("範囲 for と auto", "[sema][for-in]") {
    CHECK(codes_in_main("int s = 0; for (int i in 0..3) { s += i; }") == Codes{});
    CHECK(codes_in_main("i64 s = 0; for (i64 i in 0..3) { s += i; }") == Codes{});
    CHECK(codes_in_main("u8 a = 1; for (auto i in a..10) { u8 b = i; }") == Codes{});
    CHECK(codes_in_main("for (auto s in \"a b\".split(\" \")) { string t = s; }") == Codes{});
    CHECK(codes_in_main("for (int i in 0..3) { i = 1; }") == Codes{Code::AssignToReadOnly});
    CHECK(codes_in_main("for (i64 i in 0..3) {}") == Codes{});
    CHECK(codes_in_main("i32 a = 0; i64 b = 3; for (auto i in a..b) {}") ==
          Codes{Code::TypeMismatch});
    CHECK(codes_in_main("for (auto i in 0.0..1.0) {}") ==
          Codes{Code::InvalidOperandType, Code::InvalidOperandType});
    CHECK(codes_in_main("for (auto x in 5) {}") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("List<int> xs = [1]; for (i64 x in xs) {}") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("for (int i in 0..3) {} int j = i;") == Codes{Code::UndefinedName});
    CHECK(codes_in_main("for (auto i in 0..3) { break; continue; }") == Codes{});
    CHECK(codes_in_main("auto x = 1; i32 y = x; auto f = 1.5; f64 g = f;") == Codes{});
    CHECK(codes_in_main("auto x;") == Codes{Code::CannotInferType});
    CHECK(codes_in_main("auto xs = [];") == Codes{Code::CannotInferType});
    CHECK(codes("void g() {} void main() { auto x = g(); }") == Codes{Code::InvalidVoidType});
    CHECK(codes("void f(auto x) {} void main() {}") == Codes{Code::CannotInferType});
}

TEST_CASE("値型の T?", "[sema][optional]") {
    CHECK(codes_in_main("int? a = null; int? b = 1; a = b; a = 2; a = null;") == Codes{});
    CHECK(codes_in_main("i64? a = 1; f64? f = 1; string? s = \"x\";") == Codes{});
    CHECK(codes_in_main("int? a = 1; bool b = a == null || null != a || a == 1 || 1 == a;") ==
          Codes{});
    CHECK(codes_in_main("i64? a = 1; bool b = a == 3;") == Codes{});
    CHECK(codes_in_main("int? a = 1; int b = a ?? 0; int? c = a ?? null; int d = a ?? c ?? 1;") ==
          Codes{});
    CHECK(codes_in_main("int? a = 1; int b = a;") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("int? a = 1; string b = a ?? \"x\";") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("int a = 1; int b = a ?? 0;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("int a = 1; bool b = a == null;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("bool b = null == null;") == Codes{Code::CannotInferType});
    CHECK(codes_in_main("auto x = null;") == Codes{Code::CannotInferType});
    CHECK(codes_in_main("int? a = 1; a++;").size() == 1);
    CHECK(codes_in_main("int? a = 1; bool b = a > 0;") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("int? a = 1; if (a) {}") == Codes{Code::TypeMismatch});
    CHECK(
        codes(
            "struct P { int x = 0; } void main() { P? a = P{}; P? b = null; bool c = a == b; }") ==
        Codes{Code::InvalidOperandType});
    CHECK(codes("void f() {} void main() { void? x; }") == Codes{Code::InvalidVoidType});
}

TEST_CASE("if (T x = opt)", "[sema][optional]") {
    CHECK(codes_in_main("int? a = 1; if (int v = a) { int w = v; } else { int z = 0; }") ==
          Codes{});
    CHECK(codes_in_main("int? a = 1; if (auto v = a) { v = 3; }") == Codes{});
    CHECK(codes_in_main("int? a = 1; if (int v = a) {} int w = v;") == Codes{Code::UndefinedName});
    CHECK(codes_in_main("int? a = 1; if (int v = a) {} else { int w = v; }") ==
          Codes{Code::UndefinedName});
    CHECK(codes_in_main("int? a = 1; if (i64 v = a) {}") == Codes{Code::TypeMismatch});
    CHECK(codes_in_main("if (int v = 1) {}") == Codes{Code::InvalidOperandType});
    CHECK(codes_in_main("if (int v = null) {}") == Codes{});
}

TEST_CASE("T? の引数とオーバーロード", "[sema][optional]") {
    CHECK(codes("void f(int? x) {} void main() { f(1); f(null); int a = 1; f(a); }") == Codes{});
    CHECK(codes("void f(int? x) {} void f(int x) {} void main() { f(1); int a = 1; f(a); }") ==
          Codes{});
    CHECK(codes("void f(int? x) {} void f(string? x) {} void main() { f(null); }") ==
          Codes{Code::AmbiguousCall});
    CHECK(codes("void f(int? x) {} void f(string? x) {} void main() { f(1); f(\"a\"); }") ==
          Codes{});
    CHECK(codes("void f(ref int? x) {} void main() { int a = 1; f(ref a); }") ==
          Codes{Code::TypeMismatch});
    CHECK(codes("int? f() => 1; int? g() => null; void main() {}") == Codes{});
}

TEST_CASE("defer", "[sema][defer]") {
    CHECK(codes_in_main("int x = 0; defer x = 1; defer { x += 2; }") == Codes{});
    CHECK(codes_in_main("defer { for (auto i in 0..3) { if (i == 1) { break; } continue; } }") ==
          Codes{});
    CHECK(codes_in_main("defer return;") == Codes{Code::InvalidDefer});
    CHECK(codes_in_main("while (true) { defer break; }") == Codes{Code::InvalidDefer});
    CHECK(codes_in_main("while (true) { defer { continue; } break; }") ==
          Codes{Code::InvalidDefer});
    CHECK(codes_in_main("defer int x = 1;") == Codes{Code::InvalidDefer});
    CHECK(codes_in_main("defer if (true) {}") == Codes{Code::InvalidDefer});
    CHECK(codes_in_main("int x; defer x = 1; int y = x;") == Codes{Code::UninitializedVariable});
    CHECK(codes_in_main("defer { int z = 1; } int w = z;") == Codes{Code::UndefinedName});
    CHECK(codes_in_main("const int c = 1; defer c = 2;") == Codes{Code::AssignToReadOnly});
    // defer は return の代わりにならない
    CHECK(codes("int f() { defer { } } void main() {}") == Codes{Code::MissingReturn});
}

TEST_CASE("class の生成と参照の共有", "[sema][class]") {
    auto a = analyze_ok("class Node { public int v; public Node? next; }\n"
                        "void main() { Node a = Node(1); Node b = Node(v: 2, next: a); b.v = 3; "
                        "const Node c = a; c.v = 4; }");
    CHECK(a->init_type(1, 0).kind() == TypeKind::Class);
    CHECK(a->init_type(1, 0).name() == "Node");
    const auto* call =
        ast::cast<ast::CallExpr>(ast::cast<ast::VarDeclStmt>(&a->stmt(1, 0))->init());
    const sema::Analysis::Construction* c = a->analysis.construction_of(*call);
    REQUIRE(c != nullptr);
    CHECK(c->constructor == nullptr);
    CHECK(c->fields.size() == 1);

    // 値の要るフィールドは暗黙のコンストラクタに必ず渡す（`T?` のフィールドは null になる）
    CHECK(codes("class N { public int v; } void main() { N n = N(); }") ==
          Codes{Code::InvalidStructLiteral});
    CHECK(codes("class N { public int v = 0; } void main() { N n = N{}; }") ==
          Codes{Code::InvalidStructLiteral});
    CHECK(codes("struct S { int x; } void main() { S s = S(1); }") == Codes{Code::NotCallable});
    CHECK(codes("class N {} void main() { N n = N; }") == Codes{Code::TypeAsValue});
    // const の class の変数は差し替えられないが、中身は書き換えられる
    CHECK(codes("class N { public int v = 0; public void inc() { v += 1; } }\n"
                "void main() { const N n = N(); n.inc(); n.v = 2; n = N(); }") ==
          Codes{Code::AssignToReadOnly});
    // 引数の class のオブジェクトも中身は書き換えられる
    CHECK(codes("class N { public int v = 0; } void f(N n) { n.v = 1; } void main() {}") ==
          Codes{});
    CHECK(codes("class N { public int v = 0; } N make() => N(); void main() { make().v = 1; }") ==
          Codes{});
}

TEST_CASE("コンストラクタとデストラクタ", "[sema][class]") {
    CHECK(codes("class N { int v; public N(int v) { this.v = v; } public N() { v = 0; } }\n"
                "void main() { N a = N(1); N b = N(); }") == Codes{});
    CHECK(codes("class N { public N(int v) {} } void main() { N a = N(); }") ==
          Codes{Code::ArgumentCountMismatch});
    CHECK(codes("class N { N() {} } void main() { N a = N(); }") ==
          Codes{Code::InaccessibleMember});
    CHECK(codes("class N { public N() {} public N() {} } void main() {}") ==
          Codes{Code::DuplicateDefinition});
    CHECK(codes("class N { ~N() {} ~N() {} } void main() {}") == Codes{Code::DuplicateDefinition});
    CHECK(codes("class N { ~N(int x) {} } void main() {}") == Codes{Code::InvalidConstructor});
    CHECK(codes("class N { public N() const {} } void main() {}") == Codes{Code::InvalidModifier});
    CHECK(codes("struct S { S() {} } void main() {}") == Codes{Code::InvalidConstructor});
    CHECK(codes("struct S { ~S() {} } void main() {}") == Codes{Code::InvalidConstructor});
    CHECK(codes("unique struct S { ~S() {} } void main() {}") == Codes{});
    CHECK(codes("unique struct S { S() {} } void main() {}") == Codes{Code::InvalidConstructor});
    CHECK(codes("unique struct S { ~S() {} ~S() {} } void main() {}") ==
          Codes{Code::DuplicateDefinition});
    CHECK(codes("class N { public N() { return 1; } } void main() {}") ==
          Codes{Code::InvalidReturn});
}

TEST_CASE("コンストラクタでのフィールドの初期化", "[sema][class]") {
    CHECK(codes("class A {} class B { A a; int n = 0; A? o; public B() { a = A(); } }\n"
                "void main() {}") == Codes{});
    CHECK(codes("class A {} class B { A a; public B() {} } void main() {}") ==
          Codes{Code::UninitializedField});
    CHECK(codes("class A {} class B { A a; public B(bool c) { if (c) { a = A(); } } }\n"
                "void main() {}") == Codes{Code::UninitializedField});
    CHECK(codes("class A {} class B { A a; public B(bool c) { if (c) { return; } a = A(); } }\n"
                "void main() {}") == Codes{Code::UninitializedField});
    CHECK(codes("class B { int n; public B() { int m = n; n = 1; } } void main() {}") ==
          Codes{Code::UninitializedField});
    CHECK(codes("class B { int n; public B() { int m = this.n; this.n = 1; } } void main() {}") ==
          Codes{Code::UninitializedField});
    CHECK(codes("class B { int n; public B() { this.n = 1; int m = n; } } void main() {}") ==
          Codes{});
}

TEST_CASE("アクセス修飾子", "[sema][class]") {
    CHECK(codes("class N { int v = 0; } void main() { N n = N(); int x = n.v; }") ==
          Codes{Code::InaccessibleMember});
    CHECK(codes("class N { protected void f() {} } void main() { N n = N(); n.f(); }") ==
          Codes{Code::InaccessibleMember});
    CHECK(codes("class N { private static int k = 0; } void main() { int x = N.k; }") ==
          Codes{Code::InaccessibleMember});
    // class の中からは使える（ほかのオブジェクトのものでも）
    CHECK(codes("class N { int v = 0; public int same(N o) const => o.v + v; } void main() {}") ==
          Codes{});
    // struct のメンバは、何も書かなければ public
    CHECK(codes("struct S { int x = 0; private int y = 0; } void main() { S s = S{}; "
                "int a = s.x; int b = s.y; }") == Codes{Code::InaccessibleMember});
    CHECK(codes("struct S { int x = 0; private int y = 0; } void main() { S s = S{y: 1}; }") ==
          Codes{Code::InaccessibleMember});
}

TEST_CASE("class のメソッドと this", "[sema][class]") {
    CHECK(codes("class N { int v = 0; public N me() => this; public void set(int x) { this.v = "
                "x; } } void main() {}") == Codes{});
    CHECK(codes("class N { int v = 0; public void set() const { v = 1; } } void main() {}") ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes("class N { int v = 0; public void set() const { this.v = 1; } } void main() {}") ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes("class N { public void m() {} public void c() const { m(); } } void main() {}") ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes("class N { public void m() {} public void c() const { this.m(); } }\n"
                "void main() {}") == Codes{Code::AssignToReadOnly});
    // const メソッドの中でも、ほかのオブジェクトの中身は書き換えられる
    CHECK(codes("class N { public int v = 0; public N? o; public void c() const { if (N x = o) "
                "{ x.v = 1; } } } void main() {}") == Codes{});
}

TEST_CASE("参照型の null 安全と ?.", "[sema][optional][class]") {
    const std::string decls = "class U { public string name = \"\"; public U? next; "
                              "public void m() {} public int n() const => 1; }\n"
                              "struct P { int x = 0; void inc() { x += 1; } }\n";
    // 参照型の変数は null にならない
    CHECK(codes(decls + "void main() { U u = null; }") == Codes{Code::CannotInferType});
    CHECK(codes(decls + "void main() { U? u = null; U v = u; }") == Codes{Code::TypeMismatch});
    // `?.` の型: 中の型を `T?` にする（`T?` と void はそのまま）
    auto a = analyze_ok(decls + "void main() { U? u = U(); auto a = u?.name; auto b = u?.next; "
                                "auto c = u?.n(); u?.m(); string s = u?.name ?? \"-\"; }");
    CHECK(a->init_type(2, 1).name() == "string?");
    CHECK(a->init_type(2, 2).name() == "U?");
    CHECK(a->init_type(2, 3).name() == "i32?");
    CHECK(codes(decls + "void main() { U u = U(); auto a = u?.name; }") ==
          Codes{Code::InvalidOperandType});
    CHECK(codes(decls + "void main() { U? u = U(); u?.name = \"x\"; }") ==
          Codes{Code::InvalidAssignmentTarget});
    // 値型の中身を書き換えるメソッドは `?.` では呼べない（取り出したコピーを書き換えるので）
    CHECK(codes(decls + "void main() { P? p = P{}; p?.inc(); }") == Codes{Code::AssignToReadOnly});
    CHECK(codes(decls + "void main() { List<int>? xs = [1]; xs?.push(2); }") ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes(decls + "void main() { List<int>? xs = [1]; int n = xs?.len ?? 0; }") == Codes{});
}

TEST_CASE("weak T?", "[sema][weak]") {
    CHECK(codes("class N { public weak N? parent; public N? next; }\n"
                "void main() { N a = N(); N b = N(a, a); b.parent = null; N? p = b.parent; "
                "if (N q = b.parent) {} }") == Codes{});
    CHECK(codes("class N { weak N p; } void main() {}") == Codes{Code::InvalidWeak});
    CHECK(codes("class N { weak int? p; } void main() {}") == Codes{Code::InvalidWeak});
    CHECK(codes("struct S { int x = 0; } class N { weak S? p; } void main() {}") ==
          Codes{Code::InvalidWeak});
    CHECK(codes("class N { public weak N? p; } void f(ref N? x) {}\n"
                "void main() { N n = N(); f(ref n.p); }") == Codes{Code::InvalidWeak});
    // class は参照で持つので、自分自身の型のフィールドを持てる
    CHECK(codes("class N { N? next; } void main() {}") == Codes{});
}

TEST_CASE("継承", "[sema][class][inheritance]") {
    const std::string shapes = "class S { protected int id = 0; private int hidden = 0; "
                               "public virtual int area() const => 0; }\n"
                               "class R : S { public override int area() const => id; }\n"
                               "class Q : R { public override int area() const => 4; }\n";
    // 派生 class の値は基底 class の値として使える（T? にも）
    CHECK(codes(shapes + "int f(S s) => s.area(); void main() { S a = Q(); S? b = R(); "
                         "R? c = Q(); S? d = c; List<S> xs = [R(), Q()]; int n = f(Q()); }") ==
          Codes{});
    CHECK(codes(shapes + "void main() { S s = R(); R r = s; }") == Codes{Code::TypeMismatch});
    CHECK(codes(shapes + "void f(ref S s) {} void main() { R r = R(); f(ref r); }") ==
          Codes{Code::TypeMismatch});
    // オーバーロードは継承の段数の少ないものを選ぶ
    CHECK(codes(shapes + "void f(S s) {} void f(R r) {} void main() { f(Q()); }") == Codes{});
    // protected は派生 class から使える。private は使えない
    CHECK(codes(shapes + "class T : S { public int h() const => hidden; } void main() {}") ==
          Codes{Code::UndefinedName});
    CHECK(codes(shapes + "class T : S { public int p(S o) const => o.id; } void main() {}") ==
          Codes{});
    CHECK(codes(shapes + "void main() { S s = S(); int x = s.id; }") ==
          Codes{Code::InaccessibleMember});
    // override の検査
    CHECK(codes(shapes + "class T : S { public int area() const => 1; } void main() {}") ==
          Codes{Code::InvalidOverride});
    CHECK(codes(shapes + "class T : S { public override int area() => 1; } void main() {}") ==
          Codes{Code::InvalidOverride});
    CHECK(codes(shapes + "class T : S { public override int nope() => 1; } void main() {}") ==
          Codes{Code::InvalidOverride});
    CHECK(codes(shapes + "class T : S { int id = 1; } void main() {}") ==
          Codes{Code::InvalidInheritance});
    CHECK(codes("class A { public virtual static void f() {} } void main() {}") ==
          Codes{Code::InvalidModifier});
    CHECK(codes("struct A { virtual void f() {} } void main() {}") == Codes{Code::InvalidModifier});
    CHECK(codes("class A : A {} void main() {}") == Codes{Code::InvalidInheritance});
    CHECK(codes("struct P {} class A : P {} void main() {}") == Codes{Code::InvalidInheritance});
    CHECK(codes("class P {} struct A : P {} void main() {}") == Codes{Code::InvalidInheritance});
    CHECK(codes("class P {} class Q {} class A : P, Q {} void main() {}") ==
          Codes{Code::InvalidInheritance});
}

TEST_CASE("super(...)", "[sema][class][inheritance]") {
    const std::string base = "class B { int x; public B(int x) { this.x = x; } }\n";
    CHECK(codes(base + "class D : B { public D() { super(1); } } void main() { D d = D(); }") ==
          Codes{});
    CHECK(codes(base + "class D : B { public D() {} } void main() {}") ==
          Codes{Code::InvalidConstructor});
    CHECK(codes(base + "class D : B {} void main() {}") == Codes{Code::InvalidConstructor});
    CHECK(codes(base + "class D : B { public D() { int a = 0; super(a); } } void main() {}") ==
          Codes{Code::InvalidConstructor, Code::InvalidConstructor});
    CHECK(codes(base + "class D : B { public D() { super(\"x\"); } } void main() {}") ==
          Codes{Code::TypeMismatch});
    CHECK(codes("class A { public void f() { super(); } } void main() {}") ==
          Codes{Code::InvalidConstructor});
    // 基底 class の暗黙のコンストラクタ
    CHECK(codes("class B { public int x; } class D : B { public D() { super(x: 1); } }\n"
                "void main() { D d = D(); }") == Codes{});
    CHECK(codes("class B { public int x = 0; } class D : B { public int y = 0; }\n"
                "void main() { D d = D(y: 1); }") == Codes{});
}

TEST_CASE("interface", "[sema][interface]") {
    const std::string shape = "interface Shape { int area() const; }\n";
    // class / struct は interface を実装でき、その値は interface の値として使える
    CHECK(codes(shape + "class C : Shape { public int area() const => 1; }\n"
                        "struct P : Shape { int area() const => 2; }\n"
                        "int f(Shape s) => s.area();\n"
                        "void main() { Shape a = C(); Shape? b = P{}; List<Shape> xs = [C(), P{}]; "
                        "int n = f(P{}) + f(C()); }") == Codes{});
    // 基底 class のメソッドで実装してもよい
    CHECK(codes(shape + "class B { public int area() const => 1; } class D : B, Shape {}\n"
                        "void main() { Shape s = D(); }") == Codes{});
    // 実装していない・シグネチャが違う・public でない
    CHECK(codes(shape + "class C : Shape {} void main() {}") ==
          Codes{Code::MissingInterfaceMethod});
    CHECK(codes(shape + "class C : Shape { public int area() => 1; } void main() {}") ==
          Codes{Code::MissingInterfaceMethod});
    CHECK(codes(shape + "class C : Shape { public string area() const => \"\"; } void main() {}") ==
          Codes{Code::MissingInterfaceMethod});
    CHECK(codes(shape + "class C : Shape { private int area() const => 1; } void main() {}") ==
          Codes{Code::MissingInterfaceMethod});
    // interface に書けるのはメソッドの宣言だけ
    CHECK(codes("interface I { int x; } void main() {}") == Codes{Code::InvalidInterface});
    CHECK(codes("interface I { int f() => 1; } void main() {}") == Codes{Code::InvalidInterface});
    CHECK(codes("interface I { static int f(); } void main() {}") == Codes{Code::InvalidInterface});
    CHECK(codes(shape + "interface J : Shape {} void main() {}") == Codes{Code::InvalidInterface});
    // interface のオブジェクトは作れない。実装していない型の値は使えない
    CHECK(codes(shape + "void main() { Shape s = Shape(); }") == Codes{Code::InvalidInterface});
    CHECK(codes(shape + "class C {} void main() { Shape s = C(); }") == Codes{Code::TypeMismatch});
    CHECK(
        codes(shape + "class C : Shape, Shape { public int area() const => 1; } void main() {}") ==
        Codes{Code::InvalidInheritance});
    // interface の値から struct / class の値には戻せない
    CHECK(codes(shape + "class C : Shape { public int area() const => 1; }\n"
                        "void main() { Shape s = C(); C c = s; }") == Codes{Code::TypeMismatch});
}

TEST_CASE("辞書と集合", "[sema][map]") {
    // 型・リテラル・メソッド
    CHECK(codes(in_main(
              "Map<string, int> m = [\"a\": 1]; m[\"b\"] = 2; m[\"a\"] += 1; "
              "int n = m[\"a\"] + m.len; int? g = m.get(\"c\"); bool c = m.contains(\"a\"); "
              "bool r = m.remove(\"a\"); List<string> ks = m.keys(); "
              "List<int> vs = m.values(); m.clear();")) == Codes{});
    CHECK(codes(in_main("Set<char> s = ['a']; bool i = s.insert('b'); bool c = s.contains('a'); "
                        "bool r = s.remove('a'); int n = s.len; List<char> xs = s.items();")) ==
          Codes{});
    CHECK(codes(in_main("auto m = [1: \"one\"]; string s = m[1];")) == Codes{});
    CHECK(codes(in_main("Map<int, int> m = []; Set<int> s = [];")) == Codes{});
    // 範囲 for
    CHECK(codes(in_main("Map<string, int> m = []; int t = 0; for (auto (k, v) in m) { t += v; "
                        "string s = k; } Set<int> s = []; for (auto x in s) { t += x; }")) ==
          Codes{});
    CHECK(codes(in_main("Map<string, int> m = []; for (auto k in m) {}")) ==
          Codes{Code::InvalidOperandType});
    CHECK(codes(in_main("List<int> xs = []; for (auto (a, b) in xs) {}")) ==
          Codes{Code::InvalidOperandType});
    // キーの型
    CHECK(codes(in_main("Map<double, int> m = [];")) == Codes{Code::InvalidKeyType});
    CHECK(codes(in_main("Set<List<int>> s = [];")) == Codes{Code::InvalidKeyType});
    CHECK(codes(in_main("auto m = [1.5: 1];")) == Codes{Code::InvalidKeyType});
    CHECK(codes(in_main("Map<int> m = [];")) == Codes{Code::UnknownType});
    // 型の不一致
    CHECK(codes(in_main("Map<string, int> m = [\"a\": \"b\"];")) == Codes{Code::TypeMismatch});
    CHECK(codes(in_main("Map<string, int> m = []; int x = m[1];")) == Codes{Code::TypeMismatch});
    CHECK(codes(in_main("auto m = [\"a\": 1, \"b\": true];")) == Codes{Code::TypeMismatch});
    CHECK(codes(in_main("Map<string, int> m = [1, 2];")) == Codes{Code::TypeMismatch});
    CHECK(codes(in_main("Set<int> s = []; int x = s[0];")) == Codes{Code::InvalidOperandType});
    // const の辞書・集合は書き換えられない
    CHECK(codes(in_main("const Map<int, int> m = []; m[1] = 2;")) == Codes{Code::AssignToReadOnly});
    CHECK(codes(in_main("const Set<int> s = []; s.insert(1);")) == Codes{Code::AssignToReadOnly});
}

TEST_CASE("値を持たないケースだけの enum", "[sema][enum]") {
    const std::string color = "enum Color { Red, Green, Blue } ";
    // ケースの値と比較
    auto a = analyze_ok(color + in_main("Color c = Color.Red; bool b = c == Color.Green;"));
    CHECK(a->init_type(1, 0).name() == "Color");
    CHECK(codes(color + in_main("Color c = Color.Red; bool b = c != Color.Blue;")) == Codes{});
    // フィールド・引数・戻り値・リスト・辞書のキー
    CHECK(codes(color + "struct P { Color c = Color.Red; } Color f(Color c) { return c; } " +
                in_main("List<Color> xs = [Color.Red]; bool b = xs.contains(Color.Red); "
                        "Map<Color, int> m = [Color.Red: 1]; Set<Color> s = [];")) == Codes{});
    // 書き方の誤り
    CHECK(codes("enum E {}") == Codes{Code::InvalidEnum});
    CHECK(codes("enum E { A, A }") == Codes{Code::DuplicateDefinition});
    CHECK(codes("enum E { A } struct E {}") == Codes{Code::DuplicateDefinition});
    CHECK(codes(color + in_main("Color c = Color.Pink;")) == Codes{Code::NoSuchMember});
    CHECK(codes(color + in_main("auto c = Color;")) == Codes{Code::TypeAsValue});
    CHECK(codes(color + in_main("Color c = Color.Red();")) == Codes{Code::ArgumentCountMismatch});
    CHECK(codes(color + in_main("Color c = Color(0);")) == Codes{Code::NotCallable});
    CHECK(codes(color + in_main("int x = Color.Red;")) == Codes{Code::TypeMismatch});
    CHECK(codes(color + in_main("Color c = Color.Red; c = Color.Blue; Color.Red = c;")) ==
          Codes{Code::InvalidAssignmentTarget});
    CHECK(codes(color + in_main("enum_value(Color.Red);")) == Codes{Code::UndefinedName});
}

TEST_CASE("値を持つケースのある enum", "[sema][enum]") {
    const std::string shape = "enum Shape { Circle(f64 r), Rect(f64, f64), Empty } ";
    auto a = analyze_ok(shape + in_main("Shape s = Shape.Circle(1.0); auto t = Shape.Rect(1, 2);"));
    CHECK(a->init_type(1, 1).name() == "Shape");
    CHECK(codes(shape + in_main("Shape s = Shape.Circle(1);")) == Codes{});
    // 値の数と型
    CHECK(codes(shape + in_main("Shape s = Shape.Circle;")) == Codes{Code::ArgumentCountMismatch});
    CHECK(codes(shape + in_main("Shape s = Shape.Rect(1.0);")) ==
          Codes{Code::ArgumentCountMismatch});
    CHECK(codes(shape + in_main("Shape s = Shape.Empty();")) == Codes{Code::ArgumentCountMismatch});
    CHECK(codes(shape + in_main("Shape s = Shape.Circle(true);")) == Codes{Code::TypeMismatch});
    CHECK(codes(shape + in_main("Shape s = Shape.Circle(r: 1.0);")) ==
          Codes{Code::InvalidNamedArgument});
    // 値を持つケースのある enum は == で比べられず、辞書のキーにもできない
    CHECK(codes(shape + in_main("bool b = Shape.Empty == Shape.Empty;")) ==
          Codes{Code::InvalidOperandType, Code::InvalidOperandType});
    CHECK(codes(shape + in_main("Set<Shape> s = [];")) == Codes{Code::InvalidKeyType});
    CHECK(codes("enum E { A(void) }") == Codes{Code::InvalidVoidType});
    // 自分自身を含むケースは箱に入れる。struct は enum を通してなら自分自身を含んでよい
    auto r = analyze_ok("enum E { Leaf, Two(E, int), Wrap(S) } struct S { E e; E? e2; }");
    (void)r;
}

TEST_CASE("match", "[sema][match]") {
    const std::string decls = "enum Color { Red, Green, Blue } "
                              "enum Shape { Circle(f64 r), Rect(f64, f64), Empty } ";
    // 腕の値の型。hint がなければ最初の腕の値の型、あればどの腕も同じならその型
    auto a = analyze_ok(decls + in_main("Shape s = Shape.Empty; "
                                        "auto x = match (s) { Circle(r) => r, _ => 0.0 }; "
                                        "i64 y = match (s) { Empty => 1, _ => 2 }; "
                                        "int? z = match (s) { Empty => null, _ => 1 };"));
    CHECK(a->init_type(2, 1).name() == "f64");
    CHECK(a->init_type(2, 2).name() == "i64");
    CHECK(a->init_type(2, 3).name() == "i32?");
    {
        const auto* match =
            ast::cast<ast::MatchExpr>(ast::cast<ast::VarDeclStmt>(&a->stmt(2, 1))->init());
        const sema::Analysis::Match* m = a->analysis.match_of(*match);
        REQUIRE(m != nullptr);
        CHECK(m->holder->type().name() == "Shape");
        REQUIRE(m->result != nullptr);
        CHECK(m->result->type().name() == "f64");
        // `Circle(r)` のケースと、取り出す変数 r
        const ast::Pattern& circle = *match->arms().front().pattern;
        REQUIRE(a->analysis.pattern_case_of(circle) != nullptr);
        CHECK(a->analysis.pattern_case_of(circle)->name() == "Circle");
        const ast::Pattern& r = *ast::cast<ast::CasePattern>(&circle)->args().front();
        REQUIRE(a->analysis.pattern_var_of(r) != nullptr);
        CHECK(a->analysis.pattern_var_of(r)->is_const());
    }
    // `??` の右辺の match は中の型（`T?` にしない）
    CHECK(codes(decls + in_main("int? o = null; println(o ?? match (o) { _ => 1 });")) == Codes{});
    // 値を持たないケースの名前はケース、それ以外の名前は変数
    CHECK(codes(decls + in_main("Color c = Color.Red; "
                                "int n = match (c) { Red => 1, Green => 2, other => 3 };")) ==
          Codes{});
    // 文として書いた match: 腕の値の型はそろわなくてよく、どの腕でも代入すれば代入済み
    CHECK(codes(decls + in_main("Color c = Color.Red; int n; "
                                "match (c) { Red => n = 1, _ => { n = 2; } } println(n);")) ==
          Codes{});
    CHECK(codes(decls + in_main("Color c = Color.Red; int n; "
                                "match (c) { Red => n = 1, _ => {} } println(n);")) ==
          Codes{Code::UninitializedVariable});
    // 網羅性
    CHECK(codes(decls + in_main("Color c = Color.Red; int n = match (c) { Red => 1 };")) ==
          Codes{Code::NonExhaustiveMatch});
    CHECK(codes(in_main("bool b = true; int n = match (b) { true => 1, false => 0 };")) == Codes{});
    CHECK(codes(in_main("bool b = true; int n = match (b) { true => 1 };")) ==
          Codes{Code::NonExhaustiveMatch});
    CHECK(codes(in_main("int n = match (1) { 1 => 1 };")) == Codes{Code::NonExhaustiveMatch});
    CHECK(codes(decls + in_main("Shape s = Shape.Empty; "
                                "int n = match (s) { Circle(_) => 1, Rect(_, _) => 2 };")) ==
          Codes{Code::NonExhaustiveMatch});
    // 到達しない腕は警告
    CHECK(codes(decls + in_main("Color c = Color.Red; "
                                "int n = match (c) { _ => 1, Red => 2 };")) ==
          Codes{Code::UnreachablePattern});
    CHECK(
        codes(decls + in_main("Color c = Color.Red; "
                              "int n = match (c) { Red => 1, Green => 2, Blue => 3, _ => 4 };")) ==
        Codes{Code::UnreachablePattern});
    // 網羅性のエラーには、漏れている値の例を書く
    {
        auto e = analyze(decls + in_main("Shape s = Shape.Empty; "
                                         "int n = match (s) { Circle(_) => 1, Empty => 2 };"));
        REQUIRE(e->codes() == Codes{Code::NonExhaustiveMatch});
        CHECK(e->rendered().find("`Shape.Rect(_, _)`") != std::string::npos);
    }
    // ブロックの腕
    CHECK(codes(decls + in_main("Color c = Color.Red; "
                                "int n = match (c) { Red => { return; } _ => 1 };")) == Codes{});
    CHECK(codes(decls + in_main("Color c = Color.Red; "
                                "int n = match (c) { Red => {} _ => 1 };")) ==
          Codes{Code::InvalidMatchArm});
    // 書けない所
    CHECK(codes("struct S { int x = match (1) { _ => 1 }; }") == Codes{Code::InvalidMatchArm});
    CHECK(codes("void f(int x = match (1) { _ => 1 }) {}") == Codes{Code::InvalidMatchArm});
}

TEST_CASE("Result", "[sema][result]") {
    auto a = analyze_ok(in_main("Result<int, string> r = Ok(1); Result<void, string> v = Ok(); "
                                "auto e = r;"));
    CHECK(a->init_type(0, 0).name() == "Result<i32, string>");
    CHECK(a->init_type(0, 1).name() == "Result<void, string>");
    CHECK(a->init_type(0, 2).name() == "Result<i32, string>");
    // Ok / Err の Result の型は置かれた所から決める（`T?` の中でもよい）
    CHECK(codes("Result<int, string> f() { return Err(\"x\"); }" + in_main("")) == Codes{});
    CHECK(codes(in_main("Result<int, string>? o = Ok(1);")) == Codes{});
    CHECK(codes(in_main("auto r = Ok(1);")) == Codes{Code::CannotInferType});
    // 同じ名前の関数があれば、そちらを呼ぶ
    CHECK(codes("int Ok(int x) { return x; }" + in_main("int y = Ok(1);")) == Codes{});
    // match
    CHECK(codes(in_main("Result<int, string> r = Ok(1); "
                        "int n = match (r) { Ok(v) => v, Err(_) => 0 };")) == Codes{});
    CHECK(codes(in_main("Result<int, string> r = Ok(1); int n = match (r) { Err(_) => 0 };")) ==
          Codes{Code::NonExhaustiveMatch});
    CHECK(codes(in_main("Result<void, string> r = Ok(); "
                        "int n = match (r) { Ok => 1, Err(_) => 0 };")) == Codes{});
    // 型
    CHECK(codes(in_main("Result<int, void> r;")) == Codes{Code::InvalidVoidType});
    CHECK(codes(in_main("Result<int> r;")) == Codes{Code::UnknownType});
}

TEST_CASE("後置の ?", "[sema][try]") {
    const std::string parse = "Result<int, string> parse() { return Ok(1); } ";
    // 型は Ok の中の型
    auto a = analyze_ok(parse + "Result<int, string> f() { int n = parse()?; return Ok(n); }" +
                        in_main(""));
    (void)a;
    CHECK(codes(parse + "Result<void, string> g() { parse()?; return Ok(); }" + in_main("")) ==
          Codes{});
    CHECK(codes(parse + "Result<int, string> g() { auto x = parse()? + parse()?; return Ok(x); }" +
                in_main("")) == Codes{});
    CHECK(codes("int? h(int? o) { int v = o?; return v + 1; }" + in_main("")) == Codes{});
    // 使えない関数
    CHECK(codes(parse + "int g() { return parse()?; }" + in_main("")) == Codes{Code::InvalidTry});
    CHECK(codes(parse + "Result<int, bool> g() { return Ok(parse()?); }" + in_main("")) ==
          Codes{Code::InvalidTry});
    CHECK(codes("Result<int, string> h(int? o) { return Ok(o?); }" + in_main("")) ==
          Codes{Code::InvalidTry});
    CHECK(codes("int? h(int o) { return o?; }" + in_main("")) == Codes{Code::InvalidOperandType});
    // Result の `?.` は使えない（`(r?).m` と書く）
    CHECK(codes(parse +
                "Result<int, string> g() { Result<string, string> r = Ok(\"a\"); "
                "int n = r?.len; return Ok(n); }" +
                in_main("")) == Codes{Code::InvalidOperandType});
}

TEST_CASE("Result の値を使わないと警告する", "[sema][result]") {
    const std::string parse = "Result<int, string> parse() { return Ok(1); } ";
    CHECK(codes(parse + in_main("parse();")) == Codes{Code::UnusedResult});
    CHECK(codes(parse + in_main("(parse());")) == Codes{Code::UnusedResult});
    CHECK(codes(parse + in_main("auto r = parse(); r = parse();")) == Codes{});
    CHECK(codes(parse + "Result<int, string> f() { parse()?; return Ok(1); }" + in_main("")) ==
          Codes{});
    CHECK(codes(parse + in_main("match (1) { 1 => parse(), _ => {} }")) ==
          Codes{Code::UnusedResult});
}

TEST_CASE("Result と T? の値を取り出すメソッド", "[sema][result]") {
    auto a = analyze_ok(in_main("Result<int, string> r = Ok(1); int? o = 2; "
                                "auto a = r.unwrap(); auto b = r.unwrap_err(); "
                                "auto c = r.is_ok(); auto d = r.unwrap_or(0); "
                                "auto e = o.unwrap(); auto f = o.expect(\"none\");"));
    CHECK(a->init_type(0, 2).name() == "i32");
    CHECK(a->init_type(0, 3).name() == "string");
    CHECK(a->init_type(0, 4).name() == "bool");
    CHECK(a->init_type(0, 5).name() == "i32");
    CHECK(a->init_type(0, 6).name() == "i32");
    CHECK(a->init_type(0, 7).name() == "i32");
    CHECK(codes(in_main("Result<int, string> r = Ok(1); int x = r.unwrap_or(\"x\");")) ==
          Codes{Code::TypeMismatch});
    CHECK(codes(in_main("Result<int, string> r = Ok(1); int x = r.expect(1);")) ==
          Codes{Code::TypeMismatch});
    // `Result<void, E>` に unwrap_or はない
    CHECK(codes(in_main("Result<void, string> r = Ok(); r.unwrap_or(1);")) ==
          Codes{Code::NoSuchMember});
    // T? の unwrap_or はない（`??` を使う）
    CHECK(codes(in_main("int? o = 1; int x = o.unwrap_or(0);")) == Codes{Code::NoSuchMember});
}

TEST_CASE("ジェネリクス", "[sema][generics]") {
    auto a = analyze_ok("T id<T>(T x) => x; "
                        "struct Pair<A, B> { A first; B second; } "
                        "class Stack<T> { List<T> items = []; public T top() => items[0]; } " +
                        in_main("auto a = id(1); i64 b = id(2); auto c = Pair{1, \"x\"}; "
                                "auto d = c.second; Stack<char> s = Stack(); auto e = s.top(); "
                                "auto f = id<f32>(1);"));
    CHECK(a->init_type(3, 0) == Type{TypeKind::I32});
    CHECK(a->init_type(3, 1) == Type{TypeKind::I64});
    CHECK(a->init_type(3, 2).name() == "Pair<i32, string>");
    CHECK(a->init_type(3, 3) == Type{TypeKind::String});
    CHECK(a->init_type(3, 4).name() == "Stack<char>");
    CHECK(a->init_type(3, 5) == Type{TypeKind::Char});
    CHECK(a->init_type(3, 6) == Type{TypeKind::F32});
    // 型引数の値は呼び出しごとに記録する
    const auto* call =
        ast::cast<ast::CallExpr>(ast::cast<ast::VarDeclStmt>(&a->stmt(3, 1))->init());
    REQUIRE(a->analysis.type_args_of(*call).size() == 1);
    CHECK(a->analysis.type_args_of(*call).front() == Type{TypeKind::I64});
    // 同じ型引数なら同じ型
    const sema::Struct& pair = *a->analysis.structs().front();
    const std::vector<Type> args{TypeKind::I32, TypeKind::String};
    CHECK(a->analysis.instance_type(pair, args) == a->init_type(3, 2));
    CHECK(a->analysis.instance_type(pair, pair.type_params()) == pair.type());
    // 型引数の値の型からは、型引数でできることしかできない
    CHECK(codes("T f<T>(T a) => a * 2;" + in_main("")) == Codes{Code::InvalidOperandType});
    CHECK(codes("void f<T>(T a) { a.x; }" + in_main("")) == Codes{Code::NoSuchMember});
    CHECK(codes("T f<T>() => f();" + in_main("int x = f();")) == Codes{});
    CHECK(codes("T f<T>() => f();" + in_main("auto x = f();")) == Codes{Code::CannotInferType});
}

TEST_CASE("ジェネリック型の static フィールド", "[sema][generics]") {
    const std::string box = "struct Box<T> { static T? item = null; } ";
    auto a = analyze_ok(box + in_main("Box<int>.item = 1; auto v = Box<int>.item; "
                                      "auto n = Box<Box<bool>>.item;"));
    CHECK(a->init_type(1, 1).element() == Type{TypeKind::I32});
    CHECK(a->init_type(1, 2).element().name() == "Box<bool>");
    CHECK(codes(box + in_main("Box<int>.item = false;")) == Codes{Code::TypeMismatch});
    CHECK(codes(box + in_main("auto v = Box.item;")) == Codes{Code::InvalidGeneric});
    CHECK(codes(box + in_main("auto v = Box<int, int>.item;")) == Codes{Code::InvalidGeneric});
    CHECK(codes("class N<T> { private static int k = 0; }" + in_main("int x = N<int>.k;")) ==
          Codes{Code::InaccessibleMember});
    CHECK(codes("struct S { static int n = 0; }" + in_main("int x = S<int>.n;")) ==
          Codes{Code::InvalidGeneric});
    CHECK(codes("struct S { int n; }" + in_main("auto s = S{1}; int x = s<int>.n;")) ==
          Codes{Code::InvalidGeneric});
}

TEST_CASE("型引数の制約", "[sema][generics]") {
    // 組み込みの制約で比べられるようになる
    CHECK(codes("bool f<T: Equatable>(T a, T b) => a == b && a != b;" + in_main("")) == Codes{});
    CHECK(codes("bool f<T: Comparable>(T a, T b) => a < b && a == b;" + in_main("")) == Codes{});
    CHECK(codes("bool f<T: Equatable>(T a, T b) => a < b;" + in_main("")) ==
          Codes{Code::InvalidOperandType, Code::InvalidOperandType});
    // interface の制約で、そのメソッドを呼べる
    const std::string shape = "interface Shape { f64 area() const; } "
                              "struct Sq : Shape { f64 s; f64 area() const => s * s; } ";
    CHECK(codes(shape + "f64 f<T: Shape>(T x) => x.area();" + in_main("f64 a = f(Sq{1.0});")) ==
          Codes{});
    CHECK(codes(shape + "f64 f<T>(T x) => x.area();" + in_main("")) == Codes{Code::NoSuchMember});
    // 満たさない型引数
    CHECK(codes(shape + "f64 f<T: Shape>(T x) => x.area();" + in_main("f64 a = f(1);")) ==
          Codes{Code::UnsatisfiedConstraint});
    CHECK(codes("T f<T: Comparable>(T a) => a;" + in_main("auto a = f(true); auto b = f(1);")) ==
          Codes{Code::UnsatisfiedConstraint});
    CHECK(codes("bool f<T: Equatable>(T a) => true;" + in_main("bool a = f(true);")) == Codes{});
    CHECK(codes("struct P { int x; } T f<T: Equatable>(T a) => a;" +
                in_main("auto a = f(P{1});")) == Codes{Code::UnsatisfiedConstraint});
    CHECK(codes("struct P { int x; bool operator==(P o) const => x == o.x; } "
                "T f<T: Equatable>(T a) => a;" +
                in_main("auto a = f(P{1});")) == Codes{});
    CHECK(codes("class S<T: Comparable> {}" + in_main("auto s = S<bool>();")) ==
          Codes{Code::UnsatisfiedConstraint});
    CHECK(codes("class S<T: Comparable> {}" + in_main("S<bool> s = S();")) ==
          Codes{Code::UnsatisfiedConstraint});
    // 制約に書けないもの
    CHECK(codes("void f<T: Nope>(T x) {}" + in_main("")) == Codes{Code::InvalidGeneric});
    CHECK(codes("struct P { int x; } void f<T: P>(T x) {}" + in_main("")) ==
          Codes{Code::InvalidGeneric});
    // 制約を持つ型引数の型の名前
    auto a = analyze_ok("T f<T: Comparable>(T a) => a;" + in_main(""));
    const sema::Function& f = *a->analysis.functions().front();
    REQUIRE(f.type_params().size() == 1);
    CHECK(f.type_params().front().is_param());
}

TEST_CASE("ラムダと関数型", "[sema][lambda]") {
    auto a =
        analyze_ok("int apply(fn(int) -> int f, int x) => f(x); "
                   "List<U> map<T, U>(List<T> xs, fn(T) -> U f) => []; "
                   "int sq(int x) => x * x; " +
                   in_main("auto f = (int x) => x > 0; auto g = () { return 1; }; "
                           "int b = apply((x) => x + 1, 1); auto c = map([1], (x) => \"s\"); "
                           "auto d = sq; fn(i64) h = (x) => x; auto e = (int x) => (int y) => x;"));
    CHECK(a->init_type(3, 0).name() == "fn(i32) -> bool");
    CHECK(a->init_type(3, 1).name() == "fn() -> i32");
    CHECK(a->init_type(3, 3).name() == "List<string>");
    CHECK(a->init_type(3, 4).name() == "fn(i32) -> i32");
    CHECK(a->init_type(3, 5).name() == "fn(i64)");
    CHECK(a->init_type(3, 6).name() == "fn(i32) -> fn(i32) -> i32");
    // 同じ関数型は同じ型
    CHECK(a->init_type(3, 4) == a->analysis.type_of(*ast::cast<ast::NameExpr>(
                                    ast::cast<ast::VarDeclStmt>(&a->stmt(3, 4))->init())));
    // キャプチャ
    auto c = analyze_ok(in_main("int n = 1; int m = 2; auto f = () => n + n; "
                                "auto g = (int x) => () => x + m;"));
    const auto* f = ast::cast<ast::LambdaExpr>(ast::cast<ast::VarDeclStmt>(&c->stmt(0, 2))->init());
    REQUIRE(c->analysis.lambda_of(*f) != nullptr);
    REQUIRE(c->analysis.lambda_of(*f)->captures.size() == 1);
    CHECK(c->analysis.lambda_of(*f)->captures.front().var->name().name == "n");
    const auto* g = ast::cast<ast::LambdaExpr>(ast::cast<ast::VarDeclStmt>(&c->stmt(0, 3))->init());
    // 中のラムダが使う外側の変数は、外のラムダもキャプチャする
    REQUIRE(c->analysis.lambda_of(*g)->captures.size() == 1);
    CHECK(c->analysis.lambda_of(*g)->captures.front().var->name().name == "m");

    // 誤り
    CHECK(codes_in_main("auto f = (x) => x;") == Codes{Code::CannotInferType});
    CHECK(codes("int apply(fn(int) -> int f) => f(1);" + in_main("apply((x, y) => x);")) ==
          Codes{Code::InvalidLambda});
    CHECK(codes("int apply(fn(int) -> int f) => f(1);" + in_main("apply((x) => \"s\");")) ==
          Codes{Code::TypeMismatch});
    CHECK(codes_in_main("fn(int) f = (x) {}; f(\"a\"); f(1, 2);") ==
          Codes{Code::TypeMismatch, Code::ArgumentCountMismatch});
    CHECK(codes_in_main("auto f = () { if (true) { return 1; } };") == Codes{Code::MissingReturn});
    CHECK(codes_in_main("auto f = () { return; return 1; };") == Codes{Code::InvalidReturn});
    CHECK(codes_in_main("auto f = (int x) { break; };") == Codes{Code::JumpOutsideLoop});
    CHECK(codes_in_main("fn() f = () {}; bool b = f == f;") ==
          Codes{Code::InvalidOperandType, Code::InvalidOperandType});
    CHECK(codes("struct S { fn() f = () {}; }" + in_main("")) == Codes{Code::InvalidLambda});
    CHECK(codes("void f(fn(void, int) g) {}" + in_main("")) == Codes{Code::InvalidVoidType});
    // 値の決まった関数型の値を、別の関数型の値として使えない
    CHECK(codes_in_main("fn(int) -> int f = (int x) => x; fn(i64) -> i64 g = f;") ==
          Codes{Code::TypeMismatch});
}

TEST_CASE("自動キャプチャは読み取り専用", "[sema][lambda]") {
    CHECK(codes_in_main("int n = 0; auto f = () { n += 1; };") == Codes{Code::AssignToReadOnly});
    CHECK(codes_in_main("List<int> xs = []; auto f = () { xs.push(1); };") ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes_in_main("int n = 0; auto f = () { int m = n; m += 1; };") == Codes{});
    // class のオブジェクトの中身は共有するので書き換えられる（変数そのものは書き換えられない）
    const std::string box = "class Box { public int v = 0; } ";
    CHECK(codes(box + in_main("auto b = Box(); auto f = () { b.v = 1; };")) == Codes{});
    CHECK(codes(box + in_main("auto b = Box(); auto f = () { b = Box(); };")) ==
          Codes{Code::AssignToReadOnly});
    // struct の this はコピー、class の this は共有
    CHECK(codes("struct P { int x; fn() f() => () { x = 1; }; }" + in_main("")) ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes("class C { int x = 0; public fn() f() => () { x = 1; }; }" + in_main("")) ==
          Codes{});
    auto a = analyze_ok("class C { int x = 0; public fn() -> int f() => () => x; }" + in_main(""));
    const sema::Function& f = *a->analysis.structs().front()->methods().front();
    const auto* body = ast::cast<ast::ReturnStmt>(f.decl().body()->stmts().front());
    REQUIRE(a->analysis.lambda_of(*ast::cast<ast::LambdaExpr>(body->value())) != nullptr);
    CHECK(a->analysis.lambda_of(*ast::cast<ast::LambdaExpr>(body->value()))->captures_this);
}

TEST_CASE("ref キャプチャと escaping な引数", "[sema][lambda]") {
    const std::string each = "void each(fn(int) f) { f(1); } void later(escaping fn(int) f) {} ";
    auto a = analyze_ok(each + in_main("int t = 0; each([ref t](x) { t += x; });"));
    const auto* call = ast::cast<ast::CallExpr>(ast::cast<ast::ExprStmt>(&a->stmt(2, 1))->expr());
    const auto* lambda = ast::cast<ast::LambdaExpr>(call->arg(0));
    REQUIRE(a->analysis.lambda_of(*lambda)->captures.size() == 1);
    CHECK(a->analysis.lambda_of(*lambda)->captures.front().by_ref);
    // ref でキャプチャしたラムダは持ち出せない
    CHECK(codes(each + in_main("int t = 0; later([ref t](x) { t += x; });")) ==
          Codes{Code::EscapingValue});
    CHECK(codes(each + in_main("int t = 0; auto f = [ref t]() {};")) == Codes{Code::EscapingValue});
    CHECK(codes(each + in_main("int t = 0; [ref t]() { t = 1; }();")) == Codes{});
    // escaping でない引数
    CHECK(codes(each + "void g(fn(int) f) { each(f); f(2); each((x) => f(x)); }" + in_main("")) ==
          Codes{});
    CHECK(codes(each + "void g(fn(int) f) { later(f); }" + in_main("")) ==
          Codes{Code::EscapingValue});
    CHECK(codes(each + "void g(escaping fn(int) f) { later(f); auto h = f; }" + in_main("")) ==
          Codes{});
    CHECK(codes("void g(escaping int x) {}" + in_main("")) == Codes{Code::EscapingValue});
    // キャプチャできないもの
    CHECK(codes(each + in_main("each([ref nope](x) {});")) == Codes{Code::InvalidCapture});
    CHECK(codes(each + in_main("int t = 0; auto f = () { each([ref t](x) {}); };")) ==
          Codes{Code::InvalidCapture});
}

TEST_CASE("タプル", "[sema][tuple]") {
    auto a = analyze_ok(in_main("auto t = (1, \"a\"); auto x = t.1; (i64, bool) u = (1, true);"));
    CHECK(a->init_type(0, 0).name() == "(i32, string)");
    CHECK(a->init_type(0, 1) == Type{TypeKind::String});
    CHECK(a->init_type(0, 2).name() == "(i64, bool)");
    CHECK(codes(in_main("auto t = (1, 2); auto x = t.2;")) == Codes{Code::NoSuchMember});
    CHECK(codes(in_main("auto t = (1, 2); t.0 = 3;")) == Codes{Code::AssignToReadOnly});
    CHECK(codes(in_main("auto t = (1, 2); t = (3, 4);")) == Codes{});
    CHECK(codes(in_main("(int, int) t = (1, \"a\");")) == Codes{Code::TypeMismatch});
    CHECK(
        codes(in_main("List<(int, string)> xs = []; for (auto (n, s) in xs) { string v = s; }")) ==
        Codes{});
    CHECK(codes(in_main("List<int> xs = []; for (auto (n, s) in xs) {}")) ==
          Codes{Code::InvalidOperandType});
}

TEST_CASE("リストの関数を受け取るメソッド", "[sema][lambda]") {
    auto a = analyze_ok(in_main("List<int> xs = [1]; "
                                "auto a = xs.map((x) => \"s\"); "
                                "auto b = xs.filter((x) => x > 0); "
                                "auto c = xs.reduce(0.5, (acc, x) => acc + f64(x)); "
                                "auto d = xs.find((x) => x > 0); "
                                "auto e = xs.zip([true]); "
                                "auto f = xs.enumerate(); "
                                "auto g = xs.sort();"));
    CHECK(a->init_type(0, 1).name() == "List<string>");
    CHECK(a->init_type(0, 2).name() == "List<i32>");
    CHECK(a->init_type(0, 3) == Type{TypeKind::F64});
    CHECK(a->init_type(0, 4).name() == "i32?");
    CHECK(a->init_type(0, 5).name() == "List<(i32, bool)>");
    CHECK(a->init_type(0, 6).name() == "List<(i32, i32)>");
    CHECK(a->init_type(0, 7).name() == "List<i32>");
    // reduce の初期値の型は、置かれた場所の型から決まる
    auto r = analyze_ok(in_main("List<int> xs = []; i64 s = xs.reduce(0, (acc, x) => acc);"));
    CHECK(r->init_type(0, 1) == Type{TypeKind::I64});
    // 渡した関数は escaping でない引数として扱う
    CHECK(codes(in_main("List<int> xs = []; int t = 0; "
                        "auto ys = xs.map([ref t](x) { t += x; return x; });")) == Codes{});
    CHECK(codes("List<int> g(List<int> xs, fn(int) -> int f) => xs.map(f);" + in_main("")) ==
          Codes{});
    CHECK(codes(in_main("List<int> xs = []; auto ys = xs.map((x) {});")) ==
          Codes{Code::TypeMismatch});
    CHECK(codes(in_main("List<int> xs = []; auto ys = xs.filter((x) => 1);")) ==
          Codes{Code::TypeMismatch});
    CHECK(codes("struct P { int x; };" + in_main("List<P> ps = []; auto s = ps.sort();")) ==
          Codes{Code::InvalidOperandType});
    CHECK(codes("struct P { int x; };" +
                in_main("List<P> ps = []; auto s = ps.sort((a, b) => a.x < b.x);")) == Codes{});
    CHECK(codes(in_main("List<int> xs = []; xs.map((x) => x);")) == Codes{Code::UnusedValue});
}

TEST_CASE("unique struct の所有権の移動", "[sema][unique]") {
    const std::string h = "unique struct H { int fd; } void take(H h) {} ";
    auto a = analyze_ok(h + in_main("H a = H{1}; H b = a; take(b);"));
    const auto* decl = ast::cast<ast::VarDeclStmt>(&a->stmt(2, 1));
    CHECK(a->analysis.is_move(*ast::cast<ast::NameExpr>(decl->init())));
    // 移した後に使う
    CHECK(codes(h + in_main("H a = H{1}; H b = a; int x = a.fd;")) == Codes{Code::MovedValue});
    CHECK(codes(h + in_main("H a = H{1}; take(a); take(a);")) == Codes{Code::MovedValue});
    // 片方の枝で移す
    CHECK(codes(h + in_main("H a = H{1}; if (true) { take(a); } take(a);")) ==
          Codes{Code::MovedValue});
    CHECK(codes(h + in_main("H a = H{1}; if (true) { take(a); } else { take(a); }")) == Codes{});
    // 入れ直せば使える
    CHECK(codes(h + in_main("H a = H{1}; take(a); a = H{2}; take(a);")) == Codes{});
    // ループ
    CHECK(codes(h + in_main("H a = H{1}; while (true) { take(a); }")) == Codes{Code::MovedValue});
    CHECK(codes(h + in_main("H a = H{1}; while (true) { take(a); break; }")) == Codes{});
    CHECK(codes(h + in_main("H a = H{1}; for (int i = 0; i < 2; i++) { take(a); a = H{i}; }")) ==
          Codes{});
    // 同じ文の中で使ってから移す
    CHECK(codes(h + "void two(int x, H h) {}" + in_main("H a = H{1}; two(a.fd, a);")) ==
          Codes{Code::MovedValue});
    // 変数以外からは移せない
    CHECK(codes(h + "struct S { int x; } " +
                in_main("List<int> xs = []; H a = H{1}; auto t = a.fd; xs.push(t);")) == Codes{});
    CHECK(codes(h + "void f(ref H h) { take(h); }" + in_main("")) == Codes{Code::NotCopyable});
    CHECK(codes(h + in_main("const H a = H{1}; take(a);")) == Codes{Code::NotCopyable});
    CHECK(codes("unique struct H { int fd; H copy() const => this; }" + in_main("")) ==
          Codes{Code::NotCopyable});
    // 一時的な値はそのまま渡せる。return で移せる
    CHECK(codes(h + "H make() => H{1}; H pass(H h) => h;" + in_main("take(pass(make()));")) ==
          Codes{});
    // const ref 引数は借りるだけ（所有権は移らない。書き換えも、所有権を移すこともできない）
    const std::string borrow = h + "int peek(const ref H h) => h.fd; ";
    CHECK(codes(borrow + in_main("H a = H{1}; int x = peek(a); int y = peek(a); take(a);")) ==
          Codes{});
    CHECK(codes(borrow + in_main("H a = H{1}; int x = a.fd + peek(a);")) == Codes{});
    CHECK(codes(borrow + in_main("int x = peek(H{1});")) == Codes{});
    CHECK(codes(h + "void f(const ref H h) { take(h); }" + in_main("")) ==
          Codes{Code::NotCopyable});
    CHECK(codes(h + "void f(const ref H h) { h.fd = 1; }" + in_main("")) ==
          Codes{Code::AssignToReadOnly});
    CHECK(codes(borrow + in_main("H a = H{1}; int x = peek(ref a);")) ==
          Codes{Code::InvalidRefArgument});
    CHECK(codes("struct V { int x; V operator+(const ref V o) const => V{x + o.x}; }" +
                in_main("V a = V{1}; V b = a + a;")) == Codes{});
    // List の要素にはできる（要素をコピーする操作は使えない）
    CHECK(codes(h + in_main("List<H> xs = []; H a = H{1}; xs.push(a); xs = [H{2}, xs.pop()];")) ==
          Codes{});
    CHECK(codes(h + in_main("H a = H{1}; List<H> xs = [a]; take(a);")) == Codes{Code::MovedValue});
    CHECK(codes(h + in_main("List<H> xs = [H{1}]; List<H> ys = xs; int n = xs.len;")) ==
          Codes{Code::MovedValue});
    CHECK(codes(h + in_main("List<H> xs = [H{1}]; H a = xs[0];")) == Codes{Code::NotCopyable});
    CHECK(codes(h + in_main("List<H> xs = [H{1}]; int fd = xs[0].fd; xs[0] = H{2};")) == Codes{});
    CHECK(codes(h + in_main("List<H> xs = []; for (H x in xs) {}")) == Codes{Code::NotCopyable});
    CHECK(codes(h + in_main("List<H> xs = []; bool b = xs.any((H x) => true);")) ==
          Codes{Code::NotCopyable});
    // コピーできない値のフィールドは、unique struct と class だけが持てる
    CHECK(codes(h + "unique struct P { H a; List<H> b; } class C { H h = H{1}; }" + in_main("")) ==
          Codes{});
    CHECK(codes(h + "struct P { H a; }" + in_main("")) == Codes{Code::NotCopyable});
    CHECK(codes(h + "struct P { List<H> a; }" + in_main("")) == Codes{Code::NotCopyable});
    CHECK(codes(h + "enum E { A(H h) }" + in_main("")) == Codes{Code::NotCopyable});
    // まだほかの型の一部にできない
    CHECK(codes(h + in_main("H? x = null;")) == Codes{Code::NotCopyable});
    // ラムダにキャプチャすると、所有権がラムダに移る
    CHECK(codes(h + in_main("H a = H{1}; auto f = () => a.fd + a.fd; int x = f();")) == Codes{});
    CHECK(codes(h + in_main("H a = H{1}; auto f = () => a.fd; int x = a.fd;")) ==
          Codes{Code::MovedValue});
    CHECK(codes(h + in_main("H a = H{1}; auto f = () => take(a);")) == Codes{Code::NotCopyable});
    CHECK(codes(h + in_main("H a = H{1}; int x = a.fd + (() => a.fd)();")) ==
          Codes{Code::MovedValue});
    CHECK(codes(h + in_main("H a = H{1}; auto f = () => () => a.fd;")) == Codes{Code::NotCopyable});
    CHECK(codes(h + "void f(ref H h) { auto g = () => h.fd; }" + in_main("")) ==
          Codes{Code::NotCopyable});
    CHECK(codes(h + in_main("H a = H{1}; while (true) { auto f = () => a.fd; }")) ==
          Codes{Code::MovedValue});
}

namespace {

// 複数のモジュール（パスと中身。先頭が入口のモジュール）を意味解析したときのコード。
Codes module_codes(const std::vector<std::pair<std::string, std::string>>& modules) {
    kirx::source::SourceManager sources;
    kirx::ast::Arena arena;
    DiagnosticEngine diagnostics;
    std::vector<kirx::ast::File> files;
    files.reserve(modules.size());
    std::vector<kirx::sema::ModuleInput> inputs;
    for (const auto& [path, text] : modules) {
        const auto id = sources.add_file(path + ".kirx", text);
        REQUIRE(id.has_value());
        files.push_back(kirx::parser::parse_file(sources.file(*id), arena, diagnostics));
        std::vector<std::string> parts;
        std::string_view rest = path;
        while (!rest.empty()) {
            const std::size_t dot = rest.find('.');
            parts.emplace_back(rest.substr(0, dot));
            rest = dot == std::string_view::npos ? std::string_view{} : rest.substr(dot + 1);
        }
        inputs.push_back({.file = &files.back(), .path = std::move(parts), .imports = {}});
    }
    const auto analysis = kirx::sema::analyze(inputs, diagnostics);
    Codes result;
    for (const auto& d : diagnostics.diagnostics()) {
        result.push_back(d.code);
    }
    return result;
}

} // namespace

TEST_CASE("モジュール", "[sema][module]") {
    const std::pair<std::string, std::string> vec{
        "geometry.vec", "public struct Vec2 { int x; int y; } public int dot(Vec2 a, Vec2 b) => "
                        "a.x * b.x + a.y * b.y; int secret() => 1; public enum Dir { Up }"};
    // 修飾した名前と、{ } で取り込んだ名前
    CHECK(module_codes({{"", "import geometry.vec; void main() { vec.Vec2 a = vec.Vec2{1, 2}; "
                             "int d = vec.dot(a, a); vec.Dir x = vec.Dir.Up; }"},
                        vec}) == Codes{});
    CHECK(module_codes({{"", "import geometry.vec { Vec2, dot }; void main() { Vec2 a = Vec2{1, "
                             "2}; int d = dot(a, a); }"},
                        vec}) == Codes{});
    // ほかのモジュールの同じ名前とは重ならない
    CHECK(module_codes({{"", "import geometry.vec; int dot(int a) => a; struct Vec2 { int z; } "
                             "void main() { int d = dot(1) + vec.dot(vec.Vec2{1, 2}, vec.Vec2{3, "
                             "4}); Vec2 v = Vec2{1}; }"},
                        vec}) == Codes{});
    // public でない名前・ない名前・ないモジュール
    CHECK(module_codes({{"", "import geometry.vec; void main() { int s = vec.secret(); }"}, vec}) ==
          Codes{Code::NotPublic});
    CHECK(module_codes({{"", "import geometry.vec { secret }; void main() {}"}, vec}) ==
          Codes{Code::NotPublic});
    CHECK(module_codes({{"", "import geometry.vec { nope }; void main() {}"}, vec}) ==
          Codes{Code::UndefinedName});
    CHECK(module_codes({{"", "import geometry.nope; void main() {}"}, vec}) ==
          Codes{Code::ModuleNotFound});
    // import しなければ使えない
    CHECK(module_codes({{"", "void main() { Vec2 a = Vec2{1, 2}; }"}, vec}) ==
          Codes{Code::UnknownType, Code::UnknownType});
    // import したモジュールの名前は、ほかの名前に使えない
    CHECK(module_codes({{"", "import geometry.vec; void main() { int vec = 1; }"}, vec}) ==
          Codes{Code::DuplicateDefinition});
    // { } で取り込んだ名前と、自分の宣言がぶつかる
    CHECK(module_codes({{"", "import geometry.vec { dot }; int dot() => 1; void main() {}"},
                        vec}) == Codes{Code::DuplicateDefinition});
    // 入口の main は入口のモジュールのものだけ
    const auto main_analysis = module_codes({{"", "void main() {}"}, {"a", "void main() {}"}});
    CHECK(main_analysis == Codes{});
}

TEST_CASE("import の循環", "[sema][module]") {
    CHECK(module_codes({{"", "import a; void main() {}"},
                        {"a", "import b; public int f() => 1;"},
                        {"b", "import a; public int g() => 2;"}}) == Codes{Code::ImportCycle});
    CHECK(module_codes({{"", "import a; void main() {}"}, {"a", "import a;"}}) ==
          Codes{Code::ImportCycle});
    // 3 つで循環
    CHECK(module_codes({{"", "import a; void main() {}"},
                        {"a", "import b;"},
                        {"b", "import c;"},
                        {"c", "import a;"}}) == Codes{Code::ImportCycle});
    // ひし形（a → b → d, a → c → d）は循環ではない
    CHECK(module_codes({{"", "import a; void main() {}"},
                        {"a", "import b; import c;"},
                        {"b", "import d;"},
                        {"c", "import d;"},
                        {"d", ""}}) == Codes{});
}
