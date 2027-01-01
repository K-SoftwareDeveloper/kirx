#include "ast/arena.hpp"
#include "ast/ast.hpp"
#include "ast/dump.hpp"
#include "diag/code.hpp"
#include "diag/diagnostic.hpp"
#include "diag/render.hpp"
#include "parser/parser.hpp"
#include "source/source_manager.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_tostring.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using Catch::Matchers::ContainsSubstring;
using kirx::diag::Code;
using kirx::diag::DiagnosticEngine;
using kirx::source::SourceManager;
using kirx::source::Span;

namespace ast = kirx::ast;

template <>
struct Catch::StringMaker<Code> {
    static std::string convert(Code code) { return std::string{kirx::diag::code_id(code)}; }
};

namespace {

// span の i 番目（範囲外ならテストを失敗させる）。std::span::at() は C++26 からなので代わりに使う。
template <typename T>
T& nth(std::span<T> items, std::size_t i) {
    REQUIRE(i < items.size());
    return items.subspan(i).front();
}

// text を構文解析した結果。Arena はムーブできないので unique_ptr で持ち回る。
struct Parsed {
    SourceManager sm;
    ast::Arena arena;
    DiagnosticEngine diags;
    ast::File file;
    std::string_view text;

    [[nodiscard]] std::vector<Code> codes() const {
        std::vector<Code> result;
        result.reserve(diags.diagnostics().size());
        for (const auto& d : diags.diagnostics()) {
            result.push_back(d.code);
        }
        return result;
    }

    [[nodiscard]] std::string dump() const { return ast::dump(file); }

    [[nodiscard]] std::string_view spelling(Span s) const { return text.substr(s.begin, s.size()); }

    [[nodiscard]] std::string rendered(std::size_t i = 0) const {
        return kirx::diag::render(diags.diagnostics().at(i), sm);
    }

    // 最初の関数の本体の i 番目の文。
    [[nodiscard]] const ast::Stmt& body_stmt(std::size_t i = 0) const {
        const auto* fn = ast::cast<ast::FunctionDecl>(file.decls.front());
        return *nth(fn->body()->stmts(), i);
    }
};

std::unique_ptr<Parsed> parse(std::string text) {
    auto p = std::make_unique<Parsed>();
    const auto id = p->sm.add_file("test.kirx", std::move(text));
    REQUIRE(id.has_value());
    const auto& file = p->sm.file(*id);
    p->text = file.text();
    p->file = kirx::parser::parse_file(file, p->arena, p->diags);
    return p;
}

// エラーなく読めることを確かめてから返す
std::unique_ptr<Parsed> parse_ok(std::string text) {
    auto p = parse(std::move(text));
    INFO(p->text);
    REQUIRE(p->codes().empty());
    return p;
}

// 式 1 つを `void f() { 式; }` の中で読み、その dump。
std::string expr(std::string_view text) {
    auto p = parse_ok("void f() { " + std::string{text} + "; }");
    return ast::dump(*ast::cast<ast::ExprStmt>(&p->body_stmt())->expr());
}

// 文 1 つを `void f() { 文 }` の中で読み、その dump。
std::string stmt(std::string_view text) {
    auto p = parse_ok("void f() { " + std::string{text} + " }");
    return ast::dump(p->body_stmt());
}

} // namespace

// ---------------------------------------------------------------------------
// 式
// ---------------------------------------------------------------------------

TEST_CASE("リテラルと名前", "[parser]") {
    CHECK(expr("42") == "42");
    CHECK(expr("0xFF") == "255");
    CHECK(expr("10u8") == "10u8");
    CHECK(expr("1.5") == "1.5");
    CHECK(expr("2.0f32") == "2.0f32");
    CHECK(expr(R"("a\n")") == R"("a\n")");
    CHECK(expr("true") == "true");
    CHECK(expr("false") == "false");
    CHECK(expr("x") == "x");
}

TEST_CASE("二項演算子の優先順位は C++ と同じ", "[parser]") {
    CHECK(expr("a + b * c") == "(+ a (* b c))");
    CHECK(expr("a * b + c") == "(+ (* a b) c)");
    CHECK(expr("a % b - c / d") == "(- (% a b) (/ c d))");
    CHECK(expr("a << 1 + b") == "(<< a (+ 1 b))");
    CHECK(expr("a < b << c") == "(< a (<< b c))");
    CHECK(expr("a == b < c") == "(== a (< b c))");
    CHECK(expr("a & b == c") == "(& a (== b c))");
    CHECK(expr("a ^ b & c") == "(^ a (& b c))");
    CHECK(expr("a | b ^ c") == "(| a (^ b c))");
    CHECK(expr("a && b | c") == "(&& a (| b c))");
    CHECK(expr("a || b && c") == "(|| a (&& b c))");
    CHECK(expr("x = a || b") == "(= x (|| a b))");
    CHECK(expr("a >= b != c <= d") == "(!= (>= a b) (<= c d))");
    CHECK(expr("a > b >> c") == "(> a (>> b c))");
}

TEST_CASE("結合の向き", "[parser]") {
    // 二項演算子は左結合
    CHECK(expr("a - b - c") == "(- (- a b) c)");
    CHECK(expr("a / b * c") == "(* (/ a b) c)");
    CHECK(expr("a < b < c") == "(< (< a b) c)");
    CHECK(expr("a || b || c") == "(|| (|| a b) c)");
    // 代入は右結合
    CHECK(expr("a = b = c") == "(= a (= b c))");
    CHECK(expr("a += b -= c") == "(+= a (-= b c))");
}

TEST_CASE("複合代入", "[parser]") {
    CHECK(expr("x += 1") == "(+= x 1)");
    CHECK(expr("x -= 1") == "(-= x 1)");
    CHECK(expr("x *= 1") == "(*= x 1)");
    CHECK(expr("x /= 1") == "(/= x 1)");
    CHECK(expr("x %= 1") == "(%= x 1)");
    CHECK(expr("x <<= 1") == "(<<= x 1)");
    CHECK(expr("x >>= 1") == "(>>= x 1)");
    CHECK(expr("x &= 1") == "(&= x 1)");
    CHECK(expr("x |= 1") == "(|= x 1)");
    CHECK(expr("x ^= 1") == "(^= x 1)");
}

TEST_CASE("前置・後置の演算子", "[parser]") {
    CHECK(expr("-x") == "(- x)");
    CHECK(expr("-1") == "(- 1)");
    CHECK(expr("!x") == "(! x)");
    CHECK(expr("~x") == "(~ x)");
    CHECK(expr("++x") == "(pre++ x)");
    CHECK(expr("--x") == "(pre-- x)");
    CHECK(expr("x++") == "(post++ x)");
    CHECK(expr("x--") == "(post-- x)");
    CHECK(expr("- -x") == "(- (- x))");
    CHECK(expr("!!x") == "(! (! x))");

    // 前置は二項演算子より強く、後置は前置より強い
    CHECK(expr("-a * b") == "(* (- a) b)");
    CHECK(expr("~a & b") == "(& (~ a) b)");
    CHECK(expr("-x++") == "(- (post++ x))");
    CHECK(expr("!f(x)") == "(! (call f x))");
    CHECK(expr("a - -b") == "(- a (- b))");
    CHECK(expr("x++ + 1") == "(+ (post++ x) 1)");
}

TEST_CASE("括弧と関数呼び出し", "[parser]") {
    CHECK(expr("(a + b) * c") == "(* (paren (+ a b)) c)");
    CHECK(expr("((x))") == "(paren (paren x))");
    CHECK(expr("f()") == "(call f)");
    CHECK(expr("f(1)") == "(call f 1)");
    CHECK(expr("f(a, b + 1, g(c))") == "(call f a (+ b 1) (call g c))");
    CHECK(expr("f(a)(b)") == "(call (call f a) b)");
    CHECK(expr("println(\"hi\")") == "(call println \"hi\")");
    CHECK(expr("f(x = 1)") == "(call f (= x 1))");
}

TEST_CASE("式の範囲", "[parser]") {
    auto p = parse_ok("void f() { a + b * (c - 1); g(x)++; -y; }");
    const auto* e0 = ast::cast<ast::ExprStmt>(&p->body_stmt(0));
    CHECK(p->spelling(e0->span()) == "a + b * (c - 1);");
    CHECK(p->spelling(e0->expr()->span()) == "a + b * (c - 1)");
    const auto* bin = ast::cast<ast::BinaryExpr>(e0->expr());
    CHECK(p->spelling(bin->rhs()->span()) == "b * (c - 1)");
    CHECK(p->spelling(ast::cast<ast::BinaryExpr>(bin->rhs())->rhs()->span()) == "(c - 1)");

    const auto* e1 = ast::cast<ast::ExprStmt>(&p->body_stmt(1));
    CHECK(p->spelling(e1->expr()->span()) == "g(x)++");
    CHECK(p->spelling(ast::cast<ast::UnaryExpr>(e1->expr())->operand()->span()) == "g(x)");

    const auto* e2 = ast::cast<ast::ExprStmt>(&p->body_stmt(2));
    CHECK(p->spelling(e2->expr()->span()) == "-y");
}

// ---------------------------------------------------------------------------
// 文
// ---------------------------------------------------------------------------

TEST_CASE("変数の宣言", "[parser]") {
    CHECK(stmt("int x;") == "(var int x)");
    CHECK(stmt("i64 x = 1 + 2;") == "(var i64 x (+ 1 2))");
    CHECK(stmt("bool b = !ok;") == "(var bool b (! ok))");

    auto p = parse_ok("void f() { int x = 1; }");
    CHECK(p->spelling(p->body_stmt().span()) == "int x = 1;");
    const auto* v = ast::cast<ast::VarDeclStmt>(&p->body_stmt());
    CHECK(p->spelling(v->name().span) == "x");
    CHECK(p->spelling(v->type()->span()) == "int");
}

TEST_CASE("if / else", "[parser]") {
    CHECK(stmt("if (x) { y; }") == "(if x\n"
                                   "  (block\n"
                                   "    (expr y))\n"
                                   "  _)");
    CHECK(stmt("if (a) b; else c;") == "(if a\n"
                                       "  (expr b)\n"
                                       "  (expr c))");
    // else if は else の中の if になる
    CHECK(stmt("if (a) {} else if (b) {} else {}") == "(if a\n"
                                                      "  (block)\n"
                                                      "  (if b\n"
                                                      "    (block)\n"
                                                      "    (block)))");
    // ぶら下がり else は近い方の if に付く
    CHECK(stmt("if (a) if (b) x; else y;") == "(if a\n"
                                              "  (if b\n"
                                              "    (expr x)\n"
                                              "    (expr y))\n"
                                              "  _)");
}

TEST_CASE("while", "[parser]") {
    CHECK(stmt("while (i < 10) i++;") == "(while (< i 10)\n"
                                         "  (expr (post++ i)))");
}

TEST_CASE("C スタイルの for", "[parser]") {
    CHECK(stmt("for (int i = 0; i < 10; i++) { s += i; }") == "(for\n"
                                                              "  (var int i 0)\n"
                                                              "  (< i 10)\n"
                                                              "  (post++ i)\n"
                                                              "  (block\n"
                                                              "    (expr (+= s i))))");
    CHECK(stmt("for (;;) {}") == "(for\n"
                                 "  _\n"
                                 "  _\n"
                                 "  _\n"
                                 "  (block))");
    CHECK(stmt("for (i = 0; ; ) x;") == "(for\n"
                                        "  (expr (= i 0))\n"
                                        "  _\n"
                                        "  _\n"
                                        "  (expr x))");
}

TEST_CASE("範囲 for と auto の構文解析", "[parser]") {
    CHECK(stmt("for (int i in 0..n) x;") == "(for-in int i (.. 0 n)\n"
                                            "  (expr x))");
    CHECK(stmt("for (auto s in xs) {}") == "(for-in auto s xs\n"
                                           "  (block))");
    CHECK(stmt("for (List<int> v in vs) {}") == "(for-in List<int> v vs\n"
                                                "  (block))");
    CHECK(stmt("for auto s in xs {}") == stmt("for (auto s in xs) {}"));
    CHECK(stmt("for int i in 0..n { f(i); }") == stmt("for (int i in 0..n) { f(i); }"));
    CHECK(parse("void f() { for int i = 0; i < 3; i++ {} }")->codes() ==
          std::vector{Code::ExpectedToken});
    CHECK(!parse("auto g() => 1;")->codes().empty());
    CHECK(parse("void f() { int x = a..b; }")->codes().size() == 1);
    CHECK(stmt("auto y = 2;") == "(var auto y 2)");
}

TEST_CASE("T? と null と ??", "[parser]") {
    CHECK(stmt("int? x = null;") == "(var int? x null)");
    CHECK(stmt("List<int?>? xs;") == "(var List<int?>? xs)");
    CHECK(stmt("x = a ?? b ?? c;") == "(expr (= x (?? a (?? b c))))");
    CHECK(stmt("x = a || b ?? c;") == "(expr (= x (?? (|| a b) c)))");
    CHECK(stmt("if (int v = opt) f(v); else g();") == "(if (let int v opt)\n"
                                                      "  (expr (call f v))\n"
                                                      "  (expr (call g)))");
    CHECK(stmt("if (auto v = opt) {}") == "(if (let auto v opt)\n"
                                          "  (block)\n"
                                          "  _)");
    CHECK(stmt("if (x == y) {}") == "(if (== x y)\n"
                                    "  (block)\n"
                                    "  _)");
    CHECK(!parse("void f(List<int?"
                 "?> x) {}")
               ->codes()
               .empty());
}

TEST_CASE("defer", "[parser]") {
    CHECK(stmt("defer f();") == "(defer\n"
                                "  (expr (call f)))");
    CHECK(stmt("defer { a = 1; }") == "(defer\n"
                                      "  (block\n"
                                      "    (expr (= a 1))))");
}

TEST_CASE("return / break / continue", "[parser]") {
    CHECK(stmt("return;") == "(return)");
    CHECK(stmt("return a + 1;") == "(return (+ a 1))");
    CHECK(stmt("break;") == "(break)");
    CHECK(stmt("continue;") == "(continue)");
    CHECK(stmt("{ { } }") == "(block\n  (block))");
}

// ---------------------------------------------------------------------------
// 宣言・ファイル全体
// ---------------------------------------------------------------------------

TEST_CASE("関数の宣言", "[parser]") {
    auto p = parse_ok("int add(int a, int b) {\n"
                      "    return a + b;\n"
                      "}\n"
                      "void main() {}\n");
    CHECK(p->dump() == "(file\n"
                       "  (fn int add ((int a) (int b))\n"
                       "    (block\n"
                       "      (return (+ a b))))\n"
                       "  (fn void main ()\n"
                       "    (block)))");

    const auto* add = ast::cast<ast::FunctionDecl>(nth(p->file.decls, 0));
    CHECK(p->spelling(add->span()) == "int add(int a, int b) {\n    return a + b;\n}");
    CHECK(p->spelling(nth(add->params(), 1).span) == "int b");
    CHECK(p->spelling(add->name().span) == "add");
}

TEST_CASE("空のファイル", "[parser]") {
    auto p = parse_ok("");
    CHECK(p->file.decls.empty());
    CHECK(p->dump() == "(file)");

    auto q = parse_ok("// コメントだけ\n");
    CHECK(q->file.decls.empty());
}

TEST_CASE("FizzBuzz とフィボナッチ数", "[parser]") {
    auto p = parse_ok(R"(
int fib(int n) {
    if (n < 2) {
        return n;
    }
    return fib(n - 1) + fib(n - 2);
}

void main() {
    for (int i = 1; i <= 15; i++) {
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
    CHECK(p->dump() == R"((file
  (fn int fib ((int n))
    (block
      (if (< n 2)
        (block
          (return n))
        _)
      (return (+ (call fib (- n 1)) (call fib (- n 2))))))
  (fn void main ()
    (block
      (for
        (var int i 1)
        (<= i 15)
        (post++ i)
        (block
          (if (== (% i 15) 0)
            (block
              (expr (call println "FizzBuzz")))
            (if (== (% i 3) 0)
              (block
                (expr (call println "Fizz")))
              (if (== (% i 5) 0)
                (block
                  (expr (call println "Buzz")))
                (block
                  (expr (call println i))))))))
      (expr (call println (call fib 10)))))))");
}

// ---------------------------------------------------------------------------
// エラーと回復
// ---------------------------------------------------------------------------

TEST_CASE("`;` の書き忘れは直前のトークンの直後を指し、次の文から読み続ける", "[parser]") {
    auto p = parse("void f() {\n"
                   "    int x = 1\n"
                   "    x = 2;\n"
                   "}\n");
    REQUIRE(p->codes() == std::vector{Code::ExpectedToken});
    const auto& d = p->diags.diagnostics().front();
    CHECK(d.message == "`;` が必要なところに識別子がある");
    const auto* label = d.primary_label();
    REQUIRE(label != nullptr);
    CHECK(label->span.size() == 0);
    CHECK(label->span.begin == p->text.find("1\n") + 1);

    CHECK(p->dump() == "(file\n"
                       "  (fn void f ()\n"
                       "    (block\n"
                       "      (var int x 1)\n"
                       "      (expr (= x 2)))))");

    CHECK_THAT(p->rendered(), ContainsSubstring("error[E0200]: `;` が必要なところに識別子がある"));
    CHECK_THAT(p->rendered(), ContainsSubstring("ここに `;` が必要"));
}

TEST_CASE("同じ行で `;` がないときは `;` まで読み飛ばす", "[parser]") {
    auto p = parse("void f() {\n"
                   "    int x = 1 2 3;\n"
                   "    y;\n"
                   "}\n");
    REQUIRE(p->codes() == std::vector{Code::ExpectedToken});
    CHECK(p->dump() == "(file\n"
                       "  (fn void f ()\n"
                       "    (block\n"
                       "      (var int x 1)\n"
                       "      (expr y))))");
}

TEST_CASE("1 回の構文解析で複数のエラーを報告する", "[parser]") {
    auto p = parse("void a() { x = ; }\n"
                   "void b() { f(1 2); }\n"
                   "void c() { return 1 }\n"
                   "void d() { ok(); }\n");
    CHECK(p->codes() ==
          std::vector{Code::ExpectedExpression, Code::ExpectedToken, Code::ExpectedToken});
    // エラーのない関数も含めて、4 つとも読めている
    REQUIRE(p->file.decls.size() == 4);
    CHECK(ast::dump(*nth(p->file.decls, 3)) == "(fn void d ()\n"
                                               "  (block\n"
                                               "    (expr (call ok))))");
}

TEST_CASE("式がないところは ErrorExpr になる", "[parser]") {
    auto p = parse("void f() { x = ; y = 1 + ); z; }");
    CHECK(p->codes() == std::vector{Code::ExpectedExpression, Code::ExpectedExpression});
    CHECK(p->diags.diagnostics().at(0).message == "式が必要なところに `;` がある");
    CHECK(p->diags.diagnostics().at(1).message == "式が必要なところに `)` がある");
    CHECK(p->dump() == "(file\n"
                       "  (fn void f ()\n"
                       "    (block\n"
                       "      (expr (= x <error>))\n"
                       "      (expr (= y (+ 1 <error>)))\n"
                       "      (expr z))))");
}

TEST_CASE("閉じ括弧がないときは開き括弧も示す", "[parser]") {
    auto p = parse("void f() { g(1, 2; h(); }");
    REQUIRE(p->codes() == std::vector{Code::ExpectedToken});
    const auto& d = p->diags.diagnostics().front();
    CHECK(d.message == "`)` が必要なところに `;` がある");
    REQUIRE(d.labels.size() == 2);
    CHECK(d.labels.at(1).message == "この `(` に対応する `)` がない");
    CHECK(p->spelling(d.labels.at(1).span) == "(");
    // 後ろの文は読めている
    CHECK(ast::dump(p->body_stmt(1)) == "(expr (call h))");
}

TEST_CASE("`(` の中のエラーは `)` まで読み飛ばし、本体は読む", "[parser]") {
    auto p = parse("void f() { if (a b) { x; } while (c d e) y; }");
    CHECK(p->codes() == std::vector{Code::ExpectedToken, Code::ExpectedToken});
    CHECK(ast::dump(p->body_stmt(0)) == "(if a\n"
                                        "  (block\n"
                                        "    (expr x))\n"
                                        "  _)");
    CHECK(ast::dump(p->body_stmt(1)) == "(while c\n"
                                        "  (expr y))");
}

TEST_CASE("ブロックを伴う if / while は条件の括弧を省略できる", "[parser]") {
    CHECK(stmt("if x > 0 { y; }") == stmt("if (x > 0) { y; }"));
    CHECK(stmt("while x > 0 { x--; }") == stmt("while (x > 0) { x--; }"));
    CHECK(stmt("if (x + 1) > y { f(); }") == stmt("if ((x + 1) > y) { f(); }"));
    CHECK(stmt("if int n = value { f(n); }") == stmt("if (int n = value) { f(n); }"));
    auto p = parse("void f() { if x > 0 y; }");
    REQUIRE(p->codes() == std::vector{Code::ExpectedToken});
    CHECK_THAT(p->rendered(), ContainsSubstring("`if` の条件は `(` と `)` で囲む"));
    CHECK(ast::dump(p->body_stmt()) == stmt("if (x > 0) y;"));
    auto q = parse("void f() { while x > 0 x--; }");
    REQUIRE(q->codes() == std::vector{Code::ExpectedToken});
    CHECK_THAT(q->rendered(), ContainsSubstring("`while` の条件は `(` と `)` で囲む"));
    CHECK(ast::dump(q->body_stmt()) == stmt("while (x > 0) x--;"));
}

TEST_CASE("for の `(` の中のエラーは本体を読み飛ばさない", "[parser]") {
    auto p = parse("void f() { for (int i = 0 i < 10; i++) { x; } y; }");
    REQUIRE(p->codes() == std::vector{Code::ExpectedToken});
    CHECK(ast::dump(p->body_stmt(0)) == "(for\n"
                                        "  (var int i 0)\n"
                                        "  _\n"
                                        "  _\n"
                                        "  (block\n"
                                        "    (expr x)))");
    CHECK(ast::dump(p->body_stmt(1)) == "(expr y)");
}

TEST_CASE("空の文 `;` はエラーにする", "[parser]") {
    // C++ でよくある `if (x);` の書き間違いを防ぐ
    auto p = parse("void f() { if (x); { y; } }");
    REQUIRE(p->codes() == std::vector{Code::ExpectedExpression});
    CHECK_THAT(p->rendered(), ContainsSubstring("何もしないなら `{}` と書く"));
}

TEST_CASE("トップレベルの宣言でないものは読み飛ばす", "[parser]") {
    // エラーの後は次の関数宣言まで黙って読み飛ばす（`x = 1;` は報告しない）
    auto p = parse("42;\n"
                   "x = 1;\n"
                   "void main() { ok(); }\n"
                   "} }\n"
                   "int g() { return 1; }\n");
    CHECK(p->codes() == std::vector{Code::ExpectedDeclaration, Code::ExpectedDeclaration});
    CHECK(p->diags.diagnostics().at(0).message == "宣言が必要なところに整数リテラルがある");
    REQUIRE(p->file.decls.size() == 2);
    CHECK(ast::cast<ast::FunctionDecl>(nth(p->file.decls, 0))->name().name == "main");
    CHECK(ast::cast<ast::FunctionDecl>(nth(p->file.decls, 1))->name().name == "g");
}

TEST_CASE("まだ対応していない構文は E0204", "[parser]") {
    SECTION("式の中の予約語") {
        auto p = parse("void f() { x = self; }");
        CHECK(p->codes() == std::vector{Code::UnsupportedSyntax});
    }
}

TEST_CASE("`}` の書き忘れ", "[parser]") {
    SECTION("ファイルの終わり") {
        auto p = parse("void f() {\n    if (x) {\n        y;\n    }\n");
        REQUIRE(p->codes() == std::vector{Code::ExpectedToken});
        const auto& d = p->diags.diagnostics().front();
        CHECK(d.message == "`}` が必要なところにファイルの終わりがある");
        REQUIRE(d.labels.size() == 2);
        CHECK(d.labels.at(1).span.begin == p->text.find('{'));
    }
    SECTION("次の関数の手前") {
        auto p = parse("void f() {\n    x;\n\nvoid g() { y; }\n");
        REQUIRE(p->codes() == std::vector{Code::ExpectedToken});
        REQUIRE(p->file.decls.size() == 2);
        CHECK(ast::dump(*nth(p->file.decls, 1)) == "(fn void g ()\n"
                                                   "  (block\n"
                                                   "    (expr y)))");
    }
}

TEST_CASE("引数の書き間違い", "[parser]") {
    auto p = parse("int f(a, int) { return 1; }");
    CHECK(p->codes() == std::vector{Code::ExpectedToken, Code::ExpectedToken});
    CHECK_THAT(p->rendered(), ContainsSubstring("引数は `int a` のように型と名前の順に書く"));
    // 引数の数は変えずに残す（名前は空）
    const auto* fn = ast::cast<ast::FunctionDecl>(p->file.decls.front());
    REQUIRE(fn->params().size() == 2);
    CHECK(nth(fn->params(), 0).name.name.empty());
    CHECK(ast::dump(*fn->body()) == "(block\n  (return 1))");
}

TEST_CASE("関数の本体がない", "[parser]") {
    auto p = parse("int f();\nvoid g() {}\n");
    CHECK(p->codes() == std::vector{Code::ExpectedToken});
    REQUIRE(p->file.decls.size() == 2);
    CHECK(ast::cast<ast::FunctionDecl>(nth(p->file.decls, 0))->body()->stmts().empty());
}

TEST_CASE("字句のエラーに続けて構文のエラーを出さない", "[parser]") {
    auto p = parse("void f() {\n"
                   "    int x = 0b102;\n"
                   "    int y = 1 @ 2;\n"
                   "    int z = \"abc;\n"
                   "}\n");
    for (const Code c : p->codes()) {
        INFO(kirx::diag::code_id(c));
        CHECK(kirx::diag::code_info(c).id.starts_with("E01"));
    }
    CHECK_FALSE(p->codes().empty());
}

TEST_CASE("どこで途切れても止まらずに終わる", "[parser]") {
    // ソースを途中で切ったものすべてを読んでみる（無限ループや異常終了がないこと）
    const std::string source = R"(
int fib(int n) {
    if (n < 2) { return n; } else { return fib(n - 1) + fib(n - 2); }
}
void main() {
    for (int i = 0; i < 10; i++) { while (x) { break; } x += -i++ * (2 << 1); }
    continue;
}
)";
    for (std::size_t len = 0; len <= source.size(); ++len) {
        auto p = parse(source.substr(0, len));
        // dump で木をすべてたどる（あるべき子ノードが nullptr なら異常終了する）
        CHECK_FALSE(ast::dump(p->file).empty());
    }
}

TEST_CASE("1 文字を置き換えても止まらずに終わる", "[parser]") {
    // 1 文字ずつ別の記号に置き換えたものも読んでみる
    const std::string source =
        "void f(int a) { if (a) { g(a, 1); } for (;;) { a = (a + 1) * 2; } }";
    const char replacement = GENERATE(' ', ';', '(', ')', '{', '}', ',', '=');
    for (std::size_t i = 0; i < source.size(); ++i) {
        std::string s = source;
        s.at(i) = replacement;
        auto p = parse(s);
        CHECK_FALSE(ast::dump(p->file).empty());
    }
}

TEST_CASE("const の変数", "[parser]") {
    auto p = parse("void f() { const int x = 1; const bool b; for (const int i = 0; ; ) {} }");
    CHECK(p->codes().empty());
    CHECK(ast::dump(p->body_stmt(0)) == "(const int x 1)");
    CHECK(ast::dump(p->body_stmt(1)) == "(const bool b)");
    CHECK(ast::cast<ast::VarDeclStmt>(&p->body_stmt(0))->is_const());

    auto q = parse("void f() { const = 1; }");
    CHECK(q->codes() == std::vector{Code::ExpectedType});
}

TEST_CASE("struct の宣言", "[parser][struct]") {
    auto p = parse("struct Vec2 {\n"
                   "    f64 x = 0.0;\n"
                   "    f64 y;\n"
                   "    static int count = 0;\n"
                   "    f64 len() const { return x; }\n"
                   "    static Vec2 zero() { return Vec2{}; }\n"
                   "    Vec2 operator+(Vec2 o) const { return o; }\n"
                   "    Vec2 operator-() const { return this; }\n"
                   "};\n"
                   "struct Empty {}\n"
                   "void main() {}\n");
    CHECK(p->codes().empty());
    REQUIRE(p->file.decls.size() == 3);
    const auto* st = ast::cast<ast::StructDecl>(nth(p->file.decls, 0));
    CHECK(st->name().name == "Vec2");
    CHECK(st->fields().size() == 3);
    CHECK(st->methods().size() == 4);
    CHECK(ast::dump(*st) == "(struct Vec2\n"
                            "  (field f64 x 0.0)\n"
                            "  (field f64 y)\n"
                            "  (static-field int count 0)\n"
                            "  (fn f64 len () const\n"
                            "    (block\n"
                            "      (return x)))\n"
                            "  (fn static Vec2 zero ()\n"
                            "    (block\n"
                            "      (return (new Vec2))))\n"
                            "  (fn Vec2 operator+ ((Vec2 o)) const\n"
                            "    (block\n"
                            "      (return o)))\n"
                            "  (fn Vec2 operator- () const\n"
                            "    (block\n"
                            "      (return this))))");
    const auto* plus = nth(st->methods(), 2);
    CHECK(plus->modifiers().op == ast::OverloadableOp::Add);
    CHECK(nth(st->methods(), 0)->is_const());
    CHECK(nth(st->methods(), 1)->is_static());
}

TEST_CASE("メンバの参照と struct のリテラル", "[parser][struct]") {
    CHECK(expr("a.b.c") == "(. (. a b) c)");
    CHECK(expr("v.len() + 1") == "(+ (call (. v len)) 1)");
    CHECK(expr("Vec2{1, 2}") == "(new Vec2 1 2)");
    CHECK(expr("Vec2{y: 1.5, x: 2,}") == "(new Vec2 y: 1.5 x: 2)");
    CHECK(expr("Vec2{}.len()") == "(call (. (new Vec2) len))");
    CHECK(expr("f(Vec2{x: 1})") == "(call f (new Vec2 x: 1))");
    // `(` のない条件の後ろの `{` は本体として読む
    auto p = parse_ok("void f() { if x { return; } }");
    CHECK(ast::dump(p->body_stmt(0)) == "(if x\n  (block\n    (return))\n  _)");
}

TEST_CASE("struct の宣言のエラーから回復する", "[parser][struct]") {
    auto p = parse("struct S { int x int y; void f() { } };\nvoid main() {}\n");
    CHECK(p->codes() == std::vector{Code::ExpectedToken});
    REQUIRE(p->file.decls.size() == 2);
    CHECK(ast::cast<ast::FunctionDecl>(nth(p->file.decls, 1))->name().name == "main");
}

TEST_CASE("`=>` の本体、デフォルト引数、名前付き引数", "[parser][function]") {
    auto p = parse_ok("int sq(int x) => x * x;\n"
                      "void f(int a, int b = 2) => g(a, c: b);\n");
    REQUIRE(p->file.decls.size() == 2);
    CHECK(p->dump() == "(file\n"
                       "  (fn int sq ((int x))\n"
                       "    (block\n"
                       "      (return (* x x))))\n"
                       "  (fn void f ((int a) (int b = 2))\n"
                       "    (block\n"
                       "      (expr (call g a c: b)))))");
    CHECK(expr("f(a, b: c == d)") == "(call f a b: (== c d))");
}

TEST_CASE("ref 引数", "[parser][ref]") {
    auto p = parse_ok("void f(ref int x, int y) {}");
    CHECK(p->dump() == "(file\n"
                       "  (fn void f ((ref int x) (int y))\n"
                       "    (block)))");
    auto c = parse_ok("void f(const ref H h) {}");
    CHECK(c->dump() == "(file\n"
                       "  (fn void f ((const ref H h))\n"
                       "    (block)))");
    CHECK(expr("f(ref a, ref b.c, d: ref e)") == "(call f (ref a) (ref (. b c)) d: (ref e))");
}

TEST_CASE("文字列補間の構文", "[parser][string]") {
    CHECK(expr(R"("a{x}b{f(y):.2}c")") == R"((interp "a" x "b" (fmt (call f y) ".2") "c"))");
    CHECK(expr(R"(r"C:\{x}")") == R"("C:\\{x}")");
    CHECK(expr("\"\"\"\n    a\n      b\n    \"\"\"") == R"("a\n  b")");
    auto p = parse(R"(void f() { g("{1 +}"); h(); })");
    CHECK_FALSE(p->codes().empty());
}

TEST_CASE("List の型・リテラル・添字", "[parser][list]") {
    CHECK(stmt("List<List<int>> xs = [[1], []];") ==
          "(var List<List<int>> xs (list (list 1) (list)))");
    CHECK(stmt("Map<string, int> m;") == "(var Map<string, int> m)");
    CHECK(expr("xs[i + 1][0] = f()[2]") == "(= ([] ([] xs (+ i 1)) 0) ([] (call f) 2))");
    CHECK(expr("a < b") == "(< a b)");
    CHECK(expr("[1, 2,]") == "(list 1 2)");
}

TEST_CASE("class の宣言", "[parser][class]") {
    auto p = parse_ok("class Node {\n"
                      "    int v;\n"
                      "    public static int count = 0;\n"
                      "    public Node(int v) { this.v = v; }\n"
                      "    ~Node() {}\n"
                      "    protected int get() const => v;\n"
                      "}\n");
    CHECK(p->dump() == "(file\n"
                       "  (class Node\n"
                       "    (field int v)\n"
                       "    (static-field public int count 0)\n"
                       "    (constructor public void Node ((int v))\n"
                       "      (block\n"
                       "        (expr (= (. this v) v))))\n"
                       "    (destructor void Node ()\n"
                       "      (block))\n"
                       "    (fn protected int get () const\n"
                       "      (block\n"
                       "        (return v)))))");
    // struct にもアクセス修飾子を書ける。コンストラクタのエラーは意味解析で報告する
    auto s = parse_ok("struct P { private int x; P() {} }");
    CHECK(s->dump() == "(file\n"
                       "  (struct P\n"
                       "    (field private int x)\n"
                       "    (constructor void P ()\n"
                       "      (block))))");
    CHECK(expr("Node(1, next: n)") == "(call Node 1 next: n)");
}

TEST_CASE("?. の構文", "[parser][optional]") {
    CHECK(expr("a?.b") == "(?. a b)");
    CHECK(expr("a?.f(1)?.g") == "(?. (call (?. a f) 1) g)");
    CHECK(expr("u?.name ?? \"x\"") == "(?? (?. u name) \"x\")");
}

TEST_CASE("weak のフィールド", "[parser][weak]") {
    auto p = parse_ok("class N { public weak N? parent; }");
    CHECK(p->dump() == "(file\n"
                       "  (class N\n"
                       "    (field public weak N? parent)))");
    CHECK(parse("void f() { weak N? x = null; }")->codes().at(0) == Code::UnsupportedSyntax);
}

TEST_CASE("継承と virtual / override", "[parser][class]") {
    auto p = parse_ok("class C : B { public C() { super(1); } public override int f() const => 1; "
                      "virtual void g() {} virtual ~C() {} }");
    CHECK(p->dump() == "(file\n"
                       "  (class C : B\n"
                       "    (constructor public void C ()\n"
                       "      (block\n"
                       "        (expr (call super 1))))\n"
                       "    (fn public override int f () const\n"
                       "      (block\n"
                       "        (return 1)))\n"
                       "    (fn virtual void g ()\n"
                       "      (block))\n"
                       "    (destructor void C ()\n"
                       "      (block))))");
}

TEST_CASE("interface の宣言", "[parser][interface]") {
    auto p = parse_ok("interface I { int f(int x) const; void g(); } class C : B, I {}");
    CHECK(p->dump() == "(file\n"
                       "  (interface I\n"
                       "    (fn int f ((int x)) const)\n"
                       "    (fn void g ()))\n"
                       "  (class C : B I))");
    // interface の外では、本体のないメソッドは書けない
    CHECK(!parse("class C { void f(); }")->codes().empty());
}

TEST_CASE("辞書リテラルと分割代入の範囲 for", "[parser][map]") {
    auto p = parse_ok("void f() { auto m = [\"a\": 1, \"b\": 2]; for (auto (k, v) in m) {} }");
    CHECK(p->dump() == "(file\n"
                       "  (fn void f ()\n"
                       "    (block\n"
                       "      (var auto m (map (\"a\" 1) (\"b\" 2)))\n"
                       "      (for-in auto (k v) m\n"
                       "        (block)))))");
    // 辞書リテラルの途中で `:` を書き忘れた
    CHECK(!parse("void f() { auto m = [\"a\": 1, \"b\"]; }")->codes().empty());
}

TEST_CASE("enum の宣言", "[parser][enum]") {
    auto p = parse_ok("enum Color { Red, Green, Blue } enum Shape { Circle(float r), "
                      "Rect(float, float h), };");
    CHECK(p->dump() == "(file\n"
                       "  (enum Color\n"
                       "    (case Red)\n"
                       "    (case Green)\n"
                       "    (case Blue))\n"
                       "  (enum Shape\n"
                       "    (case Circle (float r))\n"
                       "    (case Rect (float) (float h))))");
    // ケースの代わりにメソッドを書いた
    CHECK(!parse("enum E { A, int f() { return 1; } }")->codes().empty());
    // `{` がない
    CHECK(!parse("enum E;")->codes().empty());
}

TEST_CASE("match", "[parser][match]") {
    CHECK(stmt("auto x = match (s) { Circle(r) => r, Shape.Rect(_, h) => h, Empty => 0, };") ==
          "(var auto x (match s\n"
          "  (arm (case Circle (r)) r)\n"
          "  (arm (case Shape.Rect (_ h)) h)\n"
          "  (arm Empty 0)))");
    // 腕のブロック、リテラルのパターン、文としての match（`;` はなくてよい）
    CHECK(stmt("match (n) { -1 => { f(); } 'a' => g(), \"s\" => {} true => h() }") ==
          "(expr (match n\n"
          "  (arm (- 1)\n"
          "    (block\n"
          "      (expr (call f))))\n"
          "  (arm (char U+0061) (call g))\n"
          "  (arm \"s\"\n"
          "    (block))\n"
          "  (arm true (call h))))");
    // 入れ子のパターン、enum の名前を付けたケース
    CHECK(stmt("match (e) { Add(Num(0), x) => x, Color.Red => 1 }") ==
          "(expr (match e\n"
          "  (arm (case Add ((case Num (0)) x)) x)\n"
          "  (arm (case Color.Red) 1)))");
    // 腕の間の `,` がない
    CHECK(!parse("void f() { match (x) { 1 => a 2 => b } }")->codes().empty());
    // パターンに書けないもの
    CHECK(!parse("void f() { match (x) { a + b => 1 } }")->codes().empty());
    CHECK(!parse("void f() { match (x) { \"{y}\" => 1 } }")->codes().empty());
    // `=>` がない
    CHECK(!parse("void f() { match (x) { 1 2 } }")->codes().empty());
}

TEST_CASE("後置の ?", "[parser][try]") {
    CHECK(expr("f(x)? + g()?") == "(+ (? (call f x)) (? (call g)))");
    CHECK(expr("xs[0]?") == "(? ([] xs 0))");
    CHECK(stmt("r?;") == "(expr (? r))");
    CHECK(stmt("int n = (r?).len;") == "(var int n (. (paren (? r)) len))");
}

TEST_CASE("ジェネリクスの宣言", "[parser][generics]") {
    auto p = parse_ok("T max<T: Comparable>(T a, T b) => a; "
                      "class Stack<T> { List<T> items; U map<U, V: A + B>(U x) => x; } "
                      "struct Pair<A, B> { A first; }");
    CHECK(p->dump() == "(file\n"
                       "  (fn T max<T: Comparable> ((T a) (T b))\n"
                       "    (block\n"
                       "      (return a)))\n"
                       "  (class Stack<T>\n"
                       "    (field List<T> items)\n"
                       "    (fn U map<U, V: A + B> ((U x))\n"
                       "      (block\n"
                       "        (return x))))\n"
                       "  (struct Pair<A, B>\n"
                       "    (field A first)))");
    // `>` がない、型引数の名前がない
    CHECK(!parse("T f<T(T x) => x;")->codes().empty());
    CHECK(!parse("struct S<> {}")->codes().empty());
}

TEST_CASE("型引数を書いた呼び出し・struct のリテラル", "[parser][generics]") {
    CHECK(expr("max<int>(1, 2)") == "(call max<int> 1 2)");
    CHECK(expr("Stack<List<int>>()") == "(call Stack<List<int>>)");
    CHECK(stmt("auto p = Pair<int, string>{1, \"a\"};") ==
          "(var auto p (new Pair<int, string> 1 \"a\"))");
    // `(` か `{` が続かなければ比較の式
    CHECK(expr("x = a < b > c") == "(= x (> (< a b) c))");
    CHECK(expr("f(a < b, c)") == "(call f (< a b) c)");
    // 変数の宣言
    CHECK(stmt("Pair<int, Stack<T>> p;") == "(var Pair<int, Stack<T>> p)");
}

TEST_CASE("ラムダ", "[parser][lambda]") {
    // 書き方 3 種類（`=> { ... }` も書ける）
    CHECK(expr("(int x) => x * 2") == "(lambda ((int x)) (* x 2))");
    CHECK(expr("(x, y) => x + y") == "(lambda ((x) (y)) (+ x y))");
    CHECK(expr("() => 1") == "(lambda () 1)");
    CHECK(stmt("auto h = (string msg) { log(msg); };") == "(var auto h (lambda ((string msg))\n"
                                                          "  (block\n"
                                                          "    (expr (call log msg)))))");
    CHECK(expr("(x) => { return x; }") == "(lambda ((x))\n"
                                          "  (block\n"
                                          "    (return x)))");
    CHECK(expr("(List<int> xs, int? n) => n") == "(lambda ((List<int> xs) (int? n)) n)");
    // 引数に渡す・ラムダを返すラムダ
    CHECK(expr("xs.map((x) => x * 2)") == "(call (. xs map) (lambda ((x)) (* x 2)))");
    CHECK(expr("(int x) => (int y) => x + y") == "(lambda ((int x)) (lambda ((int y)) (+ x y)))");
    // ラムダでない括弧
    CHECK(expr("(a) + b") == "(+ (paren a) b)");
    CHECK(stmt("if (x) { f(); }") == "(if x\n"
                                     "  (block\n"
                                     "    (expr (call f)))\n"
                                     "  _)");
    // 括弧のない条件の中の `(y) {` はラムダにしない
    CHECK(stmt("if x == (y) { g(); }") == stmt("if (x == (y)) { g(); }"));
    // 引数の名前がない
    CHECK(!parse("void f() { auto g = (List<int>) => 1; }")->codes().empty());
}

TEST_CASE("関数型", "[parser][lambda]") {
    auto p = parse_ok("int apply(fn(int) -> int f, int x) => f(x); "
                      "fn(int, string) -> List<int> g() => h; "
                      "void k(fn() a, fn(void) b, List<fn(int) -> bool> c) {}");
    CHECK(p->dump() == "(file\n"
                       "  (fn int apply ((fn(int) -> int f) (int x))\n"
                       "    (block\n"
                       "      (return (call f x))))\n"
                       "  (fn fn(int, string) -> List<int> g ()\n"
                       "    (block\n"
                       "      (return h)))\n"
                       "  (fn void k ((fn() a) (fn() b) (List<fn(int) -> bool> c))\n"
                       "    (block)))");
    CHECK(stmt("fn(int) -> int f = g;") == "(var fn(int) -> int f g)");
    CHECK(stmt("fn(fn(int) -> int) -> fn() h;") == "(var fn(fn(int) -> int) -> fn() h)");
    CHECK(!parse("fn int f() => 1;")->codes().empty());
}

TEST_CASE("ラムダの ref キャプチャと escaping な引数", "[parser][lambda]") {
    CHECK(expr("[ref total](int x) { total += x; }") == "(lambda [ref total] ((int x))\n"
                                                        "  (block\n"
                                                        "    (expr (+= total x))))");
    CHECK(expr("[ref a, ref b](x) => a") == "(lambda [ref a, ref b] ((x)) a)");
    CHECK(expr("[ref a]() {}()") == "(call (lambda [ref a] ()\n"
                                    "  (block)))");
    // リストのリテラルは今までどおり
    CHECK(expr("[a, b]") == "(list a b)");
    auto p = parse_ok("void on(escaping fn(string) h) {}");
    CHECK(p->dump() == "(file\n"
                       "  (fn void on ((escaping fn(string) h))\n"
                       "    (block)))");
}

TEST_CASE("タプル", "[parser][tuple]") {
    CHECK(expr("(1, \"a\")") == "(tuple 1 \"a\")");
    CHECK(expr("(a, (b, c))") == "(tuple a (tuple b c))");
    // 要素が 1 つなら括弧
    CHECK(expr("(a)") == "(paren a)");
    CHECK(expr("t.0") == "(. t 0)");
    // `0.1` は 1 つの浮動小数リテラルとして読まれるので、2 段のメンバに分ける
    CHECK(expr("t.0.1") == "(. (. t 0) 1)");
    CHECK(stmt("(int, string) t = (1, \"a\");") == "(var (int, string) t (tuple 1 \"a\"))");
    CHECK(stmt("List<(int, List<(i64, bool)>)> xs;") == "(var List<(int, List<(i64, bool)>)> xs)");
    CHECK(stmt("(int, int)? p = null;") == "(var (int, int)? p null)");
    auto p = parse_ok("(int, int) f((string, int) x) => (1, 2);");
    CHECK(p->dump() == "(file\n"
                       "  (fn (int, int) f (((string, int) x))\n"
                       "    (block\n"
                       "      (return (tuple 1 2)))))");
    CHECK(!parse("void f() { auto x = t.01; }")->codes().empty());
    CHECK(!parse("void f() { auto x = t.1u8; }")->codes().empty());
}

TEST_CASE("unique struct", "[parser][unique]") {
    auto p = parse_ok("unique struct Handle { int fd; }");
    CHECK(p->dump() == "(file\n"
                       "  (unique struct Handle\n"
                       "    (field int fd)))");
    CHECK(!parse("unique class C {}")->codes().empty());
    CHECK(!parse("unique int x;")->codes().empty());
}

TEST_CASE("import と public", "[parser][module]") {
    auto p = parse_ok("import geometry.vec;\n"
                      "import util { Pair, swap };\n"
                      "public struct S { vec.Vec2 v; }\n"
                      "public int f(vec.Vec2 a) => vec.dot(a, vec.Vec2{1, 2}) + p.vec.x;\n");
    CHECK(p->dump() == "(file\n"
                       "  (import geometry.vec)\n"
                       "  (import util {Pair swap})\n"
                       "  public (struct S\n"
                       "    (field vec.Vec2 v))\n"
                       "  public (fn int f ((vec.Vec2 a))\n"
                       "    (block\n"
                       "      (return (+ (call vec.dot a (new vec.Vec2 1 2)) (. (. p vec) x))))))");
    // 名前の範囲は `vec` から `Vec2` まで
    const auto* st = ast::cast<ast::StructDecl>(nth(p->file.decls, 0));
    CHECK(p->spelling(nth(st->fields(), 0).type->span()) == "vec.Vec2");
    // import は先頭にだけ書ける。public の後には宣言が要る
    CHECK(parse("void f() {} import a;")->codes() == std::vector{Code::ExpectedDeclaration});
    CHECK(parse("public import a;")->codes() == std::vector{Code::ExpectedDeclaration});
    CHECK(parse("import ;")->codes() == std::vector{Code::ExpectedToken});
    CHECK(parse("import a.b")->codes() == std::vector{Code::ExpectedToken});
}
