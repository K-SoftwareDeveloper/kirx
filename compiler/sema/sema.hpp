#pragma once

// 意味解析（docs/tech-stack.md §2.3）。
//
// 構文解析の結果（ast::File）を調べて、次のことを行う。
//
//   名前解決       名前（NameExpr）が、どの変数・関数を指すかを決める。
//   型検査         すべての式の型を決め、型が合っているかを検査する。暗黙の型変換はしない
//                  （i32 の値を i64 の変数に入れるのもエラー。docs/spec.md §4.1）。
//   未初期化の検査 初期値のない変数（`int x;`）を、代入する前に読んでいないかを検査する（§6.1）。
//
// 結果は AST に書き込まず、Analysis にノードをキーとした表として持つ（AST は構文だけを表す）。
// AST → KIR の変換（#16）はこの表を引いて型や名前の指す先を知る。
//
// エラーを見つけても止まらず、DiagnosticEngine に報告して続ける。型が決まらなかった式は
// TypeKind::Error にし、それを含む式では同じ原因のエラーを重ねて出さない。構文エラーの
// 跡（ErrorExpr / ErrorTypeExpr、名前の空の引数）も TypeKind::Error として黙って扱う。
//
// ## 規則（M1）
//
// スコープ
//   - トップレベルの関数は、宣言の前からでも呼べる（相互再帰ができる）。同じ名前の関数を
//     2 つ書くとエラー（オーバーロードは M2 の #24）。
//   - `{ }` ごとにスコープを作る。同じスコープで同じ名前を 2 回宣言するとエラー。内側の
//     スコープで外側と同じ名前を宣言する（隠す）のはよい。ただし C++ と同じく、関数の本体の
//     一番外側は引数と、for の本体の一番外側は for の初期化部と、同じスコープとして扱う。
//   - 変数は宣言の後から使える。初期化式の中ではまだ使えない（`int x = x;` の右辺の x は
//     外側の x を指す）。
//   - 組み込み関数 `println` は、トップレベルの関数のさらに外側のスコープにある。
//
// 型
//   - 演算子の両辺は同じ型でなければならない。シフト（<< >>）の右辺だけは、どの整数型でもよい。
//   - + - * / は整数と浮動小数、% とビット演算は整数だけ、論理演算（&& || !）は bool だけに
//     使える。== != は数値・char・bool、< <= > >= は数値と char に使える。単項の `-` は
//     符号付きの整数と浮動小数だけに使える。++ / -- は整数だけ。
//   - 型変換は `i64(x)` のように型の名前を関数のように呼んで書く（同じ名前の変数・関数が
//     なければ）。数値型どうしと、char と整数型の間で変換できる（実行時の規則は
//     runtime/include/kirx/convert.hpp）。
//   - if / while / for の条件は bool でなければならない（整数を条件にはできない）。
//   - 代入と ++ / -- の式の型は、代入先の変数の型。
//   - 関数の引数（ref なし）は読み取り専用なので、代入できない（§4.5）。
//   - `const` の変数には再代入できない。`const` の変数は宣言のときに初期値が必要。
//   - println には数値・bool・char・文字列リテラルを 1 つだけ渡せる。
//
// 数値リテラルの型
//   - 浮動小数リテラルは、サフィックス（`2.0f32`）→ 期待される浮動小数型 → f64 の順に決める。
//     f32 で表せない（無限大になる）値はエラー。サフィックスのない整数リテラルだけの式に
//     浮動小数リテラルが混ざっていれば（`1 + 2.5`）、全体を浮動小数にする。
//   - 整数リテラルは、期待される型が浮動小数ならその型になる（`f64 x = 1;`）。
//   - サフィックスがあれば（`10u8`）、その型。
//   - なければ、置かれた場所から期待される型（代入先の変数、引数、戻り値、二項演算の
//     もう一方の辺）。期待される整数型がなければ i32。
//   - 値が型の範囲に収まらなければエラー。単項の `-` の直下（括弧を挟んでもよい）にある
//     リテラルは負の値として検査する（`i8 x = -128;` はよい）。このとき、リテラルの値
//     そのもの（128）は型に収まらないことがあるので、KIR では `-` と合わせて 1 つの定数にすること。
//
// 未初期化の検査・制御の流れ
//   - 変数が「必ず代入済み」かを、制御の流れに沿って調べる。if は両方の枝で代入したときだけ
//     代入済みになる。while / for の本体の中での代入は、ループの後では代入済みとみなさない
//     （条件が最初から偽かもしれないので）。&& / || の右辺の中での代入も同じ。
//   - 条件がリテラルの `true` の while と、条件を省略した for は無限ループとして扱う
//     （ループの後に進むのは break したときだけ）。
//   - void でない関数で、return せずに本体の終わりに達しうるときはエラー。
//   - return / break / continue の後ろの到達できないコードでは、未初期化のエラーを出さない。
//
// ## 規則（M3: class）
//
//   - class は参照型（TypeKind::Class）。`Node(1)` で作る（`Node{...}` は struct だけ）。
//   - コンストラクタを書かなければ、フィールドを順に（または名前で）受け取る暗黙のコンストラクタを
//     使う。暗黙のコンストラクタは class 自身のものなので、private のフィールドにも値を渡せる。
//   - デフォルト値がなく `T?` でもないフィールド（値の要るフィールド）は、暗黙のコンストラクタ・
//     struct のリテラルで必ず値を指定し、コンストラクタでは必ず代入する。代入する前に読むとエラー。
//     `T?` のフィールドは、デフォルト値を書かなければ null。
//   - メンバのアクセス修飾子の既定は、class は private、struct は public。private のメンバは
//     その class / struct のメソッドの中から、protected のメンバは派生 class のメソッドの中からも
//     使える。
//   - class は class を 1 つだけ継承できる（struct は継承しない）。派生 class の値は基底 class の
//     値として使える（`T?` にも）。基底 class のフィールドと同じ名前のメンバは書けない。
//   - 基底 class と同じ名前のメソッドは `override` を付けてオーバーライドする。オーバーライドできる
//     のは virtual のメソッドだけで、引数の型・戻り値の型・const が同じでなければならない。
//   - 基底 class を引数なしで作れなければ、派生 class のコンストラクタは最初の文で `super(...)` を
//     呼ぶ（暗黙のコンストラクタは使えない）。
//   - class のオブジェクトの中身は、変数が const でも、ref のない引数でも書き換えられる（§4.5）。
//     書き換えられないのは、const メソッドの中の this だけ。
//   - interface には本体のない public のメソッドの宣言だけを書く（フィールド・コンストラクタ・
//     static・演算子・本体は書けず、ほかの型も継承できない）。interface
//     の値は参照（TypeKind::Class） で、interface 自体のオブジェクトは作れない。
//   - class（基底 class 1 つに加えて）と struct は interface をいくつでも実装できる。interface の
//     メソッドは、引数の型・戻り値の型・const が同じ public のメソッドで実装する（基底 class の
//     メソッドでもよい）。実装した型の値は interface の値として使える。struct の値はヒープの箱に
//     コピーして使う（以後、元の値とは別のもの）。
//   - `Map<K, V>` / `Set<T>` のキー（要素）にできるのは整数・char・bool・string。`[]` は置かれた
//     場所の型で空のリスト・辞書・集合になり、`[1, 2]` は集合の型の場所なら集合のリテラル。辞書の
//     リテラルは `["a": 1]`。`m[k] = v` はキーがなければ加え、`m[k]` を読む（`+=` なども）ときに
//     キーがなければ panic。辞書は `for (auto (k, v) in m)` で取り出す。
//
// ## 規則（M4: enum・パターンマッチ・エラー処理）
//
//   - enum は値型（TypeKind::Enum）。ケースの値は `Color.Red` / `Shape.Circle(1.0)` と書く
//     （ケースの名前だけでは書けない。値は位置で渡す）。値を持たないケースだけの enum は
//     `==` / `!=` で比べられ、辞書のキー・集合の要素にもできる。
//   - ケースの値は自分の enum を（ほかの型を通してでも）含んでよい。その値は箱に入れて持つ。
//     struct は enum を通さずに自分自身を値として含めない（`T?` を通してもいけない）。
//
// ## 規則（M5: ジェネリクスとラムダ）
//
//   - 型引数は TypeKind::Param の型として、宣言（関数・struct・class）の中で一度だけ検査する。
//     ジェネリックな struct / class に型引数を与えた型（`Stack<int>`）は、Struct と型引数の組で
//     1 つの TypeNode にする（Analysis::instance_type）。メンバの型は、使う値の型の型引数で
//     置き換えて求める（Analysis::member_type）。
//   - ジェネリックな関数の呼び出しの型引数は、引数の型から決める（Analyzer::unify）。型の決まる
//     引数 → 置かれた場所の型（戻り値の型と突き合わせる）→ 置かれた場所で型の決まる引数の順に
//     調べる。決めた値は Analysis::type_args_of で引ける。
//   - 型引数の制約は TypeNode の constraints（interface）と equatable / comparable（組み込みの
//     Equatable / Comparable）に持つ。型引数の値の比較・メソッドの呼び出しは、この制約だけで
//     検査する。interface の制約のメソッドは、その interface のメンバとして解決する（コード
//     生成で単相化した型のメソッドを静的に呼ぶ）。型引数の値が制約を満たすかは、値が決まった
//     ところで調べる（E0352）。
//   - 関数型 `fn(A) -> R` は TypeKind::Function（Analysis::function_type）。ラムダは置かれた場所の
//     型（hint）が関数型なら、型を省略した引数と戻り値の型をそこから決める。ジェネリックな関数
//     の引数では、値の決まっていない型引数の部分を TypeKind::Error にした型を hint にし、ラムダの
//     型から残りの型引数を決める。ラムダの引数・本体の変数は、ラムダを書いた関数の Variable。
//     ラムダの中で使った外側の変数は、そのラムダのキャプチャ（Analysis::lambda_of）。
//     コピーしてキャプチャした変数（struct の this も）はラムダの中で読み取り専用。
//   - タプル型 `(A, B)` は TypeKind::Tuple（Analysis::tuple_type）。要素は `t.0` で読むだけで、
//     書き換えられない（Analysis::tuple_field_of）。
//   - 関数を受け取るリストのメソッド（`xs.map(f)` など）は組み込みのメンバ。結果の型は引数で
//     決まる（map は渡した関数の戻り値の型、reduce は初期値の型）。渡す関数は escaping でない
//     引数として扱う。
//   - `unique struct` の値はコピーできない（Analysis::is_copyable）。値を受け取る位置
//     （初期化・代入・return・値で受ける引数・リテラルの要素など。require_type を呼ぶ所）で
//     変数を使うと、値を移す（Analysis::is_move）。移した後の変数を使うとエラー（E0356）。
//     変数以外（フィールド・リストの要素など）からは移せない（E0357）。「移した」状態は
//     FlowState::moved に持つ（合流ではどちらかで移していれば移したことにする）。ループの中で
//     外の変数を移したまま次の周回に入る場合と、同じ文の中で先に使った変数を移す場合もエラー。
//     コピーできない値は、unique struct・class のフィールドと List の要素にできる。そのリストでは
//     要素をコピーするメソッドと `for (... in ...)` は使えない。
//   - `[ref x]` でキャプチャしたラムダと、escaping でない関数型の引数（Variable::is_non_escaping）
//     は「持ち出せない」値。escaping でない関数型の引数に渡す式・呼び出す式（Analyzer::scoped_ok_）
//     にだけ置ける（E0355）。
//
// `string` などのまだ使えない型は E0316 にする。

#include "ast/ast.hpp"
#include "diag/diagnostic.hpp"
#include "sema/stdlib.hpp"
#include "sema/type.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace kirx::sema {

class Function;
class Struct;

// ローカル変数か、関数の引数。
class Variable {
public:
    enum class Kind : std::uint8_t {
        Local,
        Param,
    };

    Variable(Kind kind, ast::Identifier name, Type type, const Function& owner, std::uint32_t index)
        : kind_(kind), name_(name), type_(type), owner_(&owner), index_(index) {}

    [[nodiscard]] Kind kind() const { return kind_; }

    [[nodiscard]] bool is_param() const { return kind_ == Kind::Param; }

    // `const` を付けて宣言したローカル変数なら true（再代入できない）。
    [[nodiscard]] bool is_const() const { return is_const_; }

    // `ref` を付けた引数なら true（呼び出し元の変数を指し、書き換えられる）。
    [[nodiscard]] bool is_ref() const { return is_ref_; }

    // `const ref` を付けた引数なら true（呼び出し元の値を借りて読むだけ。書き換えも、
    // 所有権を移すこともできない）。
    [[nodiscard]] bool is_const_ref() const { return is_const_ref_; }

    // `escaping` を付けていない関数型の引数なら true（関数の中でだけ使える。呼ぶ・ほかの関数の
    // escaping でない引数に渡す・ラムダでキャプチャすることしかできない）。ラムダの引数は false。
    [[nodiscard]] bool is_non_escaping() const { return non_escaping_; }

    // 宣言したところの名前。
    [[nodiscard]] const ast::Identifier& name() const { return name_; }

    // 型が書き間違っていたときは TypeKind::Error。
    [[nodiscard]] Type type() const { return type_; }

    // 変数を宣言した関数。
    [[nodiscard]] const Function& owner() const { return *owner_; }

    // 関数の中での通し番号（0 から。引数が先で、ローカル変数は宣言した順）。
    // 同じ名前の変数がいくつあっても、それぞれ別の番号になる。
    [[nodiscard]] std::uint32_t index() const { return index_; }

private:
    Kind kind_;
    ast::Identifier name_;
    Type type_;
    const Function* owner_;
    std::uint32_t index_;
    bool is_const_ = false;
    bool is_ref_ = false;
    bool is_const_ref_ = false;
    bool non_escaping_ = false;

    friend class Analyzer;
};

// ソースに書かれた関数。struct のメソッドもこれで表す。
class Function {
public:
    explicit Function(const ast::FunctionDecl& decl, const Struct* owner = nullptr)
        : decl_(&decl), owner_(owner) {}

    [[nodiscard]] const ast::FunctionDecl& decl() const { return *decl_; }

    [[nodiscard]] std::string_view name() const { return decl_->name().name; }

    // メンバの可視性と名前解決に使う所有型。
    // ジェネリックな struct の init は型推論のため自由関数に展開される。
    // 生成時に関数名と戻り値の型へ同じ init キーワードの位置を割り当てる。
    // 通常の関数では名前と戻り値の型が別のトークンになるため、内部名だけで
    // 非公開メンバへのアクセス権を得ることはできない。
    [[nodiscard]] const Struct* owner() const {
        if (owner_ != nullptr) {
            return owner_;
        }
        if (return_type_.as_struct() == nullptr || !is_generic() ||
            !name().starts_with("kirxModernInit_") || decl_->return_type() == nullptr ||
            decl_->name().span.size() != 4 ||
            decl_->name().span != decl_->return_type()->span() ||
            !ast::isa<ast::GenericTypeExpr>(*decl_->return_type())) {
            return nullptr;
        }
        return return_type_.as_struct();
    }

    // 呼び出し規約と this の有無は元の宣言の種類で判定する。
    [[nodiscard]] bool is_method() const { return owner_ != nullptr; }

    // static メソッドなら true。
    [[nodiscard]] bool is_static() const { return decl_->is_static(); }

    // コンストラクタ・デストラクタか、普通の関数・メソッドか。
    [[nodiscard]] ast::FunctionKind kind() const { return decl_->function_kind(); }

    [[nodiscard]] bool is_constructor() const { return kind() == ast::FunctionKind::Constructor; }

    [[nodiscard]] bool is_destructor() const { return kind() == ast::FunctionKind::Destructor; }

    // メソッドのアクセス修飾子（書かなかったときは、持ち主の既定の値にしたもの）。
    [[nodiscard]] ast::Access access() const { return access_; }

    // 動的ディスパッチするメソッド（`virtual` か `override`）なら true。
    [[nodiscard]] bool is_virtual() const { return decl_->is_virtual() || decl_->is_override(); }

    [[nodiscard]] bool is_override() const { return decl_->is_override(); }

    // `override` のメソッドなら、オーバーライドした基底 class のメソッド。
    [[nodiscard]] const Function* overridden() const { return overridden_; }

    // const メソッド（自身を書き換えない）なら true。
    [[nodiscard]] bool is_const() const { return decl_->is_const(); }

    // `this` を使えるメソッド（static でないメソッド）なら true。
    [[nodiscard]] bool has_this() const { return is_method() && !is_static(); }

    // 演算子オーバーロードなら、その演算子。
    [[nodiscard]] std::optional<ast::OverloadableOp> op() const { return decl_->modifiers().op; }

    [[nodiscard]] Type return_type() const { return return_type_; }

    // 引数（書かれた順）。名前を読めなかった引数（構文エラー）も、数を合わせるために含む。
    [[nodiscard]] const std::vector<const Variable*>& params() const { return params_; }

    // 引数とローカル変数のすべて（Variable::index() の順）。
    [[nodiscard]] const std::vector<const Variable*>& variables() const { return variables_; }

    // 同じ名前の関数がすでにあったため、名前で呼べない関数なら true（本体の検査はしてある）。
    [[nodiscard]] bool is_duplicate() const { return is_duplicate_; }

    // 同じ名前でオーバーロードした関数の中での通し番号（宣言した順に 0 から）。
    // オーバーロードしていなければ 0。
    [[nodiscard]] std::uint32_t overload_index() const { return overload_index_; }

    // 関数自身の型引数（`T max<T>(...)` の T。TypeKind::Param）。ジェネリックな struct の
    // メソッドでは、struct の型引数は含まない（Struct::type_params()）。
    [[nodiscard]] const std::vector<Type>& type_params() const { return type_params_; }

    [[nodiscard]] bool is_generic() const { return !type_params_.empty(); }

    // 宣言したモジュール（Analysis::module_path() の添字。0 が入口のモジュール）。メソッドは
    // 持ち主の struct のモジュール。
    [[nodiscard]] std::uint32_t module() const;

    // `public` を付けたトップレベルの関数なら true。
    [[nodiscard]] bool is_public() const { return decl_->is_public(); }

    // `extern cpp { ... }` で宣言した C++ の関数（C++ の型のメソッドも）なら true。
    [[nodiscard]] bool is_extern() const { return decl_->extern_cpp() != nullptr; }

private:
    friend class Analyzer;

    const ast::FunctionDecl* decl_;
    const Struct* owner_;
    std::uint32_t module_ = 0;
    std::vector<Type> type_params_;
    Type return_type_ = TypeKind::Error;
    std::vector<const Variable*> params_;
    std::vector<const Variable*> variables_;
    bool is_duplicate_ = false;
    std::uint32_t overload_index_ = 0;
    ast::Access access_ = ast::Access::Public;
    const Function* overridden_ = nullptr;
};

// struct のフィールド（static フィールドも含む）。
class Field {
public:
    Field(const ast::FieldDecl& decl, Type type, const Struct& owner, std::uint32_t index)
        : decl_(&decl), type_(type), owner_(&owner), index_(index) {}

    [[nodiscard]] const ast::FieldDecl& decl() const { return *decl_; }

    [[nodiscard]] std::string_view name() const { return decl_->name.name; }

    [[nodiscard]] Type type() const { return type_; }

    [[nodiscard]] const Struct& owner() const { return *owner_; }

    [[nodiscard]] bool is_static() const { return decl_->is_static; }

    // `weak T?`（弱い参照）なら true。type() は `T?`（読むと、対象が壊れていれば null）。
    [[nodiscard]] bool is_weak() const { return decl_->is_weak; }

    // `const` のフィールド（コンストラクタの中でだけ代入できる）なら true。
    [[nodiscard]] bool is_const() const { return decl_->is_const; }

    // アクセス修飾子（書かなかったときは、持ち主の既定の値にしたもの）。
    [[nodiscard]] ast::Access access() const { return access_; }

    // デフォルト値（static フィールドなら初期値）。なければ nullptr。
    [[nodiscard]] const ast::Expr* default_value() const { return decl_->default_value; }

    // インスタンスのフィールドなら Struct::fields() の、static フィールドなら
    // Struct::static_fields() の中での位置。
    [[nodiscard]] std::uint32_t index() const { return index_; }

private:
    friend class Analyzer;

    const ast::FieldDecl* decl_;
    Type type_;
    const Struct* owner_;
    std::uint32_t index_;
    ast::Access access_ = ast::Access::Public;
};

// struct のメンバ（名前で引いた結果）。
using Member = std::variant<const Field*, const Function*>;

// ソースに書かれた struct。class（参照型）もこれで表す。
class Struct {
public:
    explicit Struct(const ast::StructDecl& decl) : decl_(&decl) {
        node_.name = std::string{decl.name().name};
        node_.struct_decl = this;
    }

    Struct(const Struct&) = delete;
    Struct& operator=(const Struct&) = delete;
    Struct(Struct&&) = delete;
    Struct& operator=(Struct&&) = delete;
    ~Struct() = default;

    [[nodiscard]] const ast::StructDecl& decl() const { return *decl_; }

    [[nodiscard]] std::string_view name() const { return decl_->name().name; }

    [[nodiscard]] bool is_class() const { return decl_->is_class(); }

    // `unique struct`（コピーできない値型）なら true。
    [[nodiscard]] bool is_unique() const { return decl_->is_unique(); }

    [[nodiscard]] bool is_interface() const { return decl_->is_interface(); }

    // `shared class`（別のスレッドに渡せる class。docs/spec.md §14.1）なら true。
    [[nodiscard]] bool is_shared() const { return decl_->is_shared(); }

    // 宣言したモジュール（Analysis::module_path() の添字）。
    [[nodiscard]] std::uint32_t module() const { return module_; }

    // `public` を付けて宣言したなら true（ほかのモジュールから使える）。
    [[nodiscard]] bool is_public() const { return decl_->is_public(); }

    // `extern cpp { ... }` で宣言した C++ の型なら true（値型。docs/spec.md §9.2）。
    [[nodiscard]] bool is_extern() const { return decl_->extern_cpp() != nullptr; }

    // struct なら TypeKind::Struct、class と interface なら TypeKind::Class の型（interface の値も
    // 参照で、オブジェクトを共有する）。ジェネリックなら、宣言の中で使う自分自身の型
    // （`Stack<T>`。型引数は type_params()）。
    [[nodiscard]] Type type() const { return Type{kind(), &node_}; }

    [[nodiscard]] TypeKind kind() const {
        return is_class() || is_interface() ? TypeKind::Class : TypeKind::Struct;
    }

    // 型引数（`class Stack<T>` の T。TypeKind::Param）。ジェネリックでなければ空。
    [[nodiscard]] const std::vector<Type>& type_params() const { return node_.args; }

    [[nodiscard]] bool is_generic() const { return !node_.args.empty(); }

    // type_params() と同じ長さで、その型引数の値をフィールドに値として（ヒープを通さずに）
    // 持つなら true（`struct Pair<A, B> { A first; List<B> rest; }` なら A だけ true）。
    // `Pair<Vec2, int>` は Vec2 を値として含む。
    [[nodiscard]] const std::vector<bool>& value_params() const { return value_params_; }

    // 実装すると書いた interface（`class Sprite : Drawable` の Drawable。書かれた順）。
    [[nodiscard]] const std::vector<const Struct*>& interfaces() const { return interfaces_; }

    // iface を（基底 class を通してでも）実装していれば true。
    [[nodiscard]] bool implements(const Struct& iface) const {
        for (const Struct* s = this; s != nullptr; s = s->base_) {
            for (const Struct* i : s->interfaces_) {
                if (i == &iface) {
                    return true;
                }
            }
        }
        return false;
    }

    // メンバのアクセス修飾子を書かなかったときの既定の値（class は private、struct は public）。
    [[nodiscard]] ast::Access default_access() const {
        return is_class() ? ast::Access::Private : ast::Access::Public;
    }

    // コンストラクタ（書かれた順）。class でコンストラクタを書かなかったときは空で、
    // フィールドを順に受け取る暗黙のコンストラクタを使う。
    [[nodiscard]] const std::vector<const Function*>& constructors() const { return constructors_; }

    // デストラクタ。なければ nullptr。
    [[nodiscard]] const Function* destructor() const { return destructor_; }

    // 基底 class（`class Circle : Shape` の Shape）。なければ nullptr。
    [[nodiscard]] const Struct* base() const { return base_; }

    // other と同じか、other を（間接的にでも）継承していれば true。
    [[nodiscard]] bool is_subclass_of(const Struct& other) const {
        for (const Struct* s = this; s != nullptr; s = s->base_) {
            if (s == &other) {
                return true;
            }
        }
        return false;
    }

    // インスタンスのフィールド（書かれた順）。
    [[nodiscard]] const std::vector<const Field*>& fields() const { return fields_; }

    // static フィールド（書かれた順）。
    [[nodiscard]] const std::vector<const Field*>& static_fields() const { return static_fields_; }

    // メソッド（static メソッド、演算子、コンストラクタ、デストラクタも含む。書かれた順）。
    [[nodiscard]] const std::vector<std::unique_ptr<Function>>& methods() const { return methods_; }

    // 名前でメンバ（フィールドかメソッド）を引く。見つからなければ基底 class から引く。
    // 演算子は引けない。
    [[nodiscard]] std::optional<Member> find_member(std::string_view name) const;
    // 演算子オーバーロードのメソッド。arity は演算子の左辺を除いた引数の数（二項なら 1）。
    [[nodiscard]] const Function* find_operator(ast::OverloadableOp op, std::size_t arity) const;

private:
    friend class Analyzer;

    const ast::StructDecl* decl_;
    TypeNode node_;
    std::uint32_t module_ = 0;
    std::vector<std::unique_ptr<Field>> field_storage_;
    std::vector<const Field*> fields_;
    std::vector<const Field*> static_fields_;
    std::vector<std::unique_ptr<Function>> methods_;
    std::unordered_map<std::string_view, Member> members_;
    std::vector<const Function*> constructors_;
    const Function* destructor_ = nullptr;
    const Struct* base_ = nullptr;
    std::vector<const Struct*> interfaces_;
    std::vector<bool> value_params_;
};

class Enum;

// enum のケース 1 つ。
class EnumCase {
public:
    EnumCase(const ast::EnumCaseDecl& decl, const Enum& owner, std::uint32_t index)
        : decl_(&decl), owner_(&owner), index_(index) {}

    [[nodiscard]] const ast::EnumCaseDecl& decl() const { return *decl_; }

    [[nodiscard]] std::string_view name() const { return decl_->name.name; }

    [[nodiscard]] const Enum& owner() const { return *owner_; }

    // enum の中での位置（書かれた順に 0 から）。
    [[nodiscard]] std::uint32_t index() const { return index_; }

    // ケースが持つ値の型（書かれた順）。型を書き間違えた値は TypeKind::Error。
    [[nodiscard]] const std::vector<Type>& fields() const { return fields_; }

    // fields() と同じ長さで、値として自分の enum を（ほかの型を通してでも）含むため、ヒープの
    // 箱に入れて持つ値なら true。enum の値は書き換えられないので、箱は共有してよい。
    [[nodiscard]] const std::vector<bool>& boxed() const { return boxed_; }

private:
    friend class Analyzer;

    const ast::EnumCaseDecl* decl_;
    const Enum* owner_;
    std::uint32_t index_;
    std::vector<Type> fields_;
    std::vector<bool> boxed_;
};

// ソースに書かれた enum（値型）。
class Enum {
public:
    explicit Enum(const ast::EnumDecl& decl) : decl_(&decl) {
        node_.name = std::string{decl.name().name};
        node_.enum_decl = this;
    }

    Enum(const Enum&) = delete;
    Enum& operator=(const Enum&) = delete;
    Enum(Enum&&) = delete;
    Enum& operator=(Enum&&) = delete;
    ~Enum() = default;

    [[nodiscard]] const ast::EnumDecl& decl() const { return *decl_; }

    [[nodiscard]] std::string_view name() const { return decl_->name().name; }

    [[nodiscard]] Type type() const { return Type{TypeKind::Enum, &node_}; }

    // 宣言したモジュール（Analysis::module_path() の添字）。
    [[nodiscard]] std::uint32_t module() const { return module_; }

    // `public` を付けて宣言したなら true。
    [[nodiscard]] bool is_public() const { return decl_->is_public(); }

    // ケース（書かれた順）。
    [[nodiscard]] const std::vector<std::unique_ptr<EnumCase>>& cases() const { return cases_; }

    // 名前でケースを引く。なければ nullptr。
    [[nodiscard]] const EnumCase* find_case(std::string_view name) const {
        for (const auto& c : cases_) {
            if (c->name() == name) {
                return c.get();
            }
        }
        return nullptr;
    }

    // どのケースも値を持たない（`enum Color { Red, Green, Blue }` のような）enum なら true。
    [[nodiscard]] bool is_simple() const {
        return std::ranges::all_of(cases_, [](const auto& c) { return c->fields().empty(); });
    }

private:
    friend class Analyzer;

    const ast::EnumDecl* decl_;
    TypeNode node_;
    std::uint32_t module_ = 0;
    std::vector<std::unique_ptr<EnumCase>> cases_;
};

// 組み込みの型（string など）のメンバ。
enum class BuiltinMember : std::uint8_t {
    // `s.len`: 文字列のバイト数（int）。読むだけ。
    StringLen,
    // `s.split(sep)`: sep で区切った部分のリスト（List<string>）。
    StringSplit,
    // `s.contains(part)`: part を含むなら true。
    StringContains,
    // `s.chars()`: 文字（Unicode スカラ値）のリスト（List<char>）。
    StringChars,
    // `xs.len`: 要素の数（int）。読むだけ。
    ListLen,
    ListCapacity,
    // `a.len`: 固定長の配列の要素の数（int）。
    ArrayLen,
    // `xs.as_ptr()` / `xs.as_mut_ptr()`: リスト・固定長の配列の要素の並びの先頭を指す生ポインタ
    // （`*const T` / `*T`）。as_mut_ptr はリストを書き換えるので、ほかと共有していれば先に複製
    // する。リストを書き換えるまで（要素を加えるなど）使える。
    ListAsPtr,
    ListAsMutPtr,
    // `p.read_c_string()`: `*const u8` / `*const i8` の指す、0 で終わる C の文字列を読む
    // （unsafe の中だけ。null なら空文字列）。
    PointerReadCString,
    // `xs.push(v)`: 最後に v を加える（書き換える）。
    ListPush,
    // `xs.pop()`: 最後の要素を取り除いて返す（書き換える）。空なら panic。
    ListPop,
    // `xs.clear()`: 空にする（書き換える）。
    WithSlice,
    WithSpan,
    ListReserve,
    ListSetAllocator,
    ListClear,
    ListClearKeepCapacity,
    // `xs.contains(v)`: v と等しい要素があれば true。
    ListContains,
    // 関数を受け取るメソッド。どれもリストを書き換えず、新しい値を返す。渡す関数は escaping で
    // ない引数として扱う（`[ref x]` でキャプチャしたラムダも渡せる）。
    // `xs.map(f)`: f(x) のリスト（List<U>。U は f の戻り値の型）。
    ListMap,
    // `xs.filter(f)`: f(x) が true の要素のリスト。
    ListFilter,
    // `xs.reduce(init, f)`: acc = f(acc, x) を順に適用した値（init と同じ型 U）。
    ListReduce,
    // `xs.sort()`: 小さい順に並べたリスト（要素は Comparable）。`xs.sort(less)`: less(a, b) が
    // true なら a を前にする。どちらも安定。
    ListSort,
    // `xs.find(f)`: f(x) が true の最初の要素（`T?`）。
    ListFind,
    // `xs.any(f)` / `xs.all(f)`: bool。
    ListAny,
    ListAll,
    // `xs.zip(ys)`: 組のリスト `List<(T, U)>`（短い方に合わせる）。
    ListZip,
    // `xs.enumerate()`: 添字と要素の組のリスト `List<(int, T)>`。
    ListEnumerate,
    // `xs.for_each(f)`: 要素ごとに f を呼ぶ（void）。
    ListForEach,
    // `m.len`: 組の数（int）。読むだけ。
    MapLen,
    // `m.get(k)`: k の値（`V?`）。なければ null。
    MapGet,
    // `m.contains(k)`: k があれば true。
    MapContains,
    // `m.remove(k)`: k を取り除く（書き換える）。あったら true。
    MapRemove,
    // `m.clear()`: 空にする（書き換える）。
    MapClear,
    // `m.keys()`: キーのリスト（小さい順）。
    MapKeys,
    // `m.values()`: 値のリスト（キーの小さい順）。
    MapValues,
    // `s.len`: 要素の数（int）。読むだけ。
    SetLen,
    // `s.contains(v)`: v があれば true。
    SetContains,
    // `s.insert(v)`: v を加える（書き換える）。なかったら true。
    SetInsert,
    // `s.remove(v)`: v を取り除く（書き換える）。あったら true。
    SetRemove,
    // `s.clear()`: 空にする（書き換える）。
    SetClear,
    // `s.items()`: 要素のリスト（小さい順）。
    SetItems,
    // `r.is_ok()`: Ok なら true。
    ResultIsOk,
    // `r.is_err()`: Err なら true。
    ResultIsErr,
    // `r.unwrap()`: Ok の値。Err なら panic。
    ResultUnwrap,
    // `r.unwrap_err()`: Err の値。Ok なら panic。
    ResultUnwrapErr,
    // `r.expect(msg)`: Ok の値。Err なら msg を表示して panic。
    ResultExpect,
    // `r.unwrap_or(v)`: Ok の値。Err なら v。
    ResultUnwrapOr,
    // `o.unwrap()`: 中の値。null なら panic。
    OptionalUnwrap,
    // `o.expect(msg)`: 中の値。null なら msg を表示して panic。
    OptionalExpect,
    // `Mutex<T>`（docs/spec.md §14）。`m.get()`: 値のコピー、`m.set(v)`、`m.update(f)`: f(値) に
    // 置き換える（f は fn(T) -> T）。
    MutexGet,
    MutexSet,
    MutexUpdate,
    // `Atomic<T>`。`a.load()` / `a.store(v)` / `a.fetch_add(n)` / `a.fetch_sub(n)`（整数だけ。前の
    // 値を返す）/ `a.exchange(v)`（前の値を返す）/ `a.compare_exchange(expected,
    // desired)`（bool）。
    AtomicLoad,
    AtomicStore,
    AtomicFetchAdd,
    AtomicFetchSub,
    AtomicExchange,
    AtomicCompareExchange,
    // `Channel<T>`。`c.send(v)` / `c.receive()`（`T?`。閉じていて空なら null）/ `c.close()`。
    ChannelSend,
    ChannelReceive,
    ChannelClose,
    // `s.spawn(f)`: f（fn() -> T）を新しいスレッドで動かす（thread.Handle<T>）。
    ScopeSpawn,
    // `h.join()`: スレッドが終わるのを待って結果を受け取る（T）。
    HandleThen,
    HandleJoin,
    HandleReady,
    // リストの並列版のメソッド（スレッドプールで動かす）。渡す関数の決まりは map などと同じで、
    // さらに別のスレッドに渡せるものでなければならない。`par_reduce(init, f)` の f は
    // fn(T, T) -> T（結合的で、init は単位元）。
    ListParMap,
    ListParFilter,
    ListParForEach,
    ListParReduce,
};

enum class BuiltinFunction : std::uint8_t {
    // `println(x)`: 整数か文字列リテラルを 1 つ受け取り、改行を付けて標準出力に書く。
    Println,
    // `print(x)`: println と同じだが、改行を付けない。
    Print,
    // 標準ライブラリの関数（`math.sqrt` など。stdlib.hpp）。どの関数かは呼び出しごとに
    // Analysis::native_call_of で引く。
    Native,
};

// 組み込みの型の値を作る・std.thread の関数を呼ぶ式（Analysis::thread_call_of）。
enum class ThreadCall : std::uint8_t {
    // `Mutex<T>(v)` / `Mutex(v)`
    MutexNew,
    // `Atomic<T>(v)` / `Atomic(v)`
    AtomicNew,
    // `Channel<T>()`
    ChannelNew,
    // `thread.scope(f)`（f は fn(thread.Scope) -> R。結果は R）
    Scope,
};

// 名前が指すもの。Field は、メソッドの中で `x` のように書いたフィールド（`this.x` の意味）か
// static フィールド。Function はメソッドのこともある（メソッドの中で書いた `length()`）。
using Symbol = std::variant<const Variable*, const Function*, BuiltinFunction, const Field*,
                            const Struct*, const Enum*>;

// 意味解析の結果。解析した ast::File（とその Arena）が生きている間だけ使える。
class Analysis {
public:
    Analysis() = default;
    Analysis(const Analysis&) = delete;
    Analysis& operator=(const Analysis&) = delete;
    Analysis(Analysis&&) = default;
    Analysis& operator=(Analysis&&) = default;
    ~Analysis() = default;

    // トップレベルの関数（書かれた順。is_duplicate() のものも含む）。
    [[nodiscard]] const std::vector<std::unique_ptr<Function>>& functions() const {
        return functions_;
    }

    // struct（書かれた順）。
    [[nodiscard]] const std::vector<std::unique_ptr<Struct>>& structs() const { return structs_; }

    // enum（書かれた順）。
    [[nodiscard]] const std::vector<std::unique_ptr<Enum>>& enums() const { return enums_; }

    // enum の値を作る式（`Color.Red` の MemberExpr、`Shape.Circle(1.0)` の CallExpr）なら、その
    // ケース。
    [[nodiscard]] const EnumCase* enum_case_of(const ast::Expr& expr) const;

    // 入口のモジュールのトップレベルの関数を名前で探す（is_duplicate() のものは見つからない）。
    [[nodiscard]] const Function* find_function(std::string_view name) const;

    // モジュールの数と、i 番目のモジュールのパス（0 は入口のモジュールで、空）。
    [[nodiscard]] std::size_t module_count() const { return module_paths_.size(); }

    [[nodiscard]] const std::vector<std::string>& module_path(std::uint32_t i) const {
        return module_paths_.at(i);
    }

    // i 番目のモジュールが直接 import したモジュール（重なりなし、書いた順）。
    [[nodiscard]] const std::vector<std::uint32_t>& module_imports(std::uint32_t i) const {
        return module_imports_.at(i);
    }

    // i 番目のモジュールの `import cpp "..."` のヘッダ（書いた順。`<vector>` / `mylib.hpp`）。
    [[nodiscard]] const std::vector<std::string>& module_cpp_includes(std::uint32_t i) const {
        return module_cpp_includes_.at(i);
    }

    // `extern cpp` で宣言した関数・型の C++ の名前（`::std::sqrt`、`::mylib::Engine`）。
    // メソッドなら C++ のメンバの名前（`step`）。
    [[nodiscard]] static std::string cpp_name(const ast::Decl& decl);

    // i 番目のモジュールで宣言したものの C++ の名前の前に付ける文字列。入口のモジュールは空、
    // ほかは `8geometry3vec_` のように、パスの各部分の長さと名前を並べたもの（ほかと重ならない）。
    [[nodiscard]] static std::string module_prefix(const std::vector<std::string>& path);

    [[nodiscard]] const Function* function_of(const ast::FunctionDecl& decl) const;

    // 式の型。呼び出しの callee（`f(x)` の `f`）には型がないので nullopt。
    // 整数リテラルは、決まった型になる。
    [[nodiscard]] std::optional<Type> type_of(const ast::Expr& expr) const;

    // 名前の指すもの。見つからなかった名前（エラーは報告済み）は nullopt。
    [[nodiscard]] std::optional<Symbol> symbol_of(const ast::NameExpr& expr) const;

    // 変数の宣言が作った変数。
    [[nodiscard]] const Variable* variable_of(const ast::VarDeclStmt& stmt) const;

    // 呼び出しの形の型変換（`i64(x)`）なら、変換先の型。関数呼び出しなら nullopt。
    [[nodiscard]] std::optional<Type> conversion_of(const ast::CallExpr& expr) const;

    // メンバの参照が指すもの。`Vec2.zero` のような static メンバも含む。
    [[nodiscard]] std::optional<Member> member_of(const ast::MemberExpr& expr) const;

    // 演算子オーバーロードを呼ぶ式（BinaryExpr / UnaryExpr / 複合代入の AssignExpr）なら、
    // 呼ぶメソッド。
    [[nodiscard]] const Function* operator_of(const ast::Expr& expr) const;

    // class のオブジェクトを作る呼び出し `Node(1)`。
    struct Construction {
        const Struct* cls = nullptr;
        // 呼ぶコンストラクタ。暗黙のコンストラクタなら nullptr。
        const Function* constructor = nullptr;
        // 暗黙のコンストラクタのとき、各引数（書かれた順）が入るフィールド。
        std::vector<const Field*> fields;
    };

    [[nodiscard]] const Construction* construction_of(const ast::CallExpr& expr) const;

    // 派生 class のコンストラクタの最初の文 `super(...)` なら、基底 class の初期化。
    [[nodiscard]] const Construction* super_call_of(const ast::CallExpr& expr) const;

    // struct のリテラルの各値（書かれた順）が入るフィールド。
    [[nodiscard]] const std::vector<const Field*>*
    literal_fields_of(const ast::StructLiteralExpr& expr) const;

    // 範囲 for で使う変数。
    struct ForInVariables {
        // ループ変数（読み取り専用）。
        const Variable* var = nullptr;
        // 範囲なら今の値（ループ変数の元）、リストなら取り出すリストのコピー。
        const Variable* first = nullptr;
        // 範囲なら終わりの値、リストなら次に取り出す要素の添字（i32）。
        const Variable* second = nullptr;
        // 辞書の分割代入 `auto (k, v)` の v（読み取り専用）。var は k。そうでなければ nullptr。
        // 辞書・集合は、キー（要素）のリストを first に、辞書の値のリストを values に入れて、
        // リストと同じように取り出す。
        const Variable* value_var = nullptr;
        const Variable* values = nullptr;
        // 辞書のコピー（キーのリストと値のリストを作るために、辞書を一度だけ評価して入れておく）。
        const Variable* map = nullptr;
        // 要素が 2 個のタプルのリストの分割代入 `auto (i, x)` なら true。var は要素の .0、
        // value_var は .1（values と map は使わない）。
        bool tuple_pair = false;
    };

    [[nodiscard]] const ForInVariables* for_in_of(const ast::ForInStmt& stmt) const;

    // 要素の型が element のリストの型。同じ要素の型なら同じ Type（同じ TypeNode）を返す。
    [[nodiscard]] Type list_type(Type element) const;

    [[nodiscard]] Type view_type(Type element, bool writable) const {
        return compound_type(writable ? TypeKind::SpanView : TypeKind::Slice, element);
    }

    // 中の型が inner の `T?` の型。
    [[nodiscard]] Type optional_type(Type inner) const;

    // 要素の型が element の集合の型。
    [[nodiscard]] Type set_type(Type element) const;

    // キーの型が key、値の型が value の辞書の型。
    [[nodiscard]] Type map_type(Type key, Type value) const;

    // 成功の値の型が ok（void でもよい）、エラーの値の型が err の `Result<T, E>` の型。
    [[nodiscard]] Type result_type(Type ok, Type err) const;

    // 引数の型が params、戻り値の型が ret の関数型 `fn(int) -> bool`（is_c なら C の関数ポインタの
    // 型 `extern fn(int) -> bool`）。
    [[nodiscard]] Type function_type(std::span<const Type> params, Type ret,
                                     bool is_c = false) const;

    // C の関数ポインタの型の値として使う、トップレベルの関数の名前なら、その型（キャプチャの
    // ないコールバック。C++ では関数のアドレスにする）。
    [[nodiscard]] std::optional<Type> c_callback_of(const ast::Expr& expr) const {
        const auto it = c_callbacks_.find(&expr);
        return it == c_callbacks_.end() ? std::nullopt : std::optional{it->second};
    }

    // 要素の型が elements（2 個以上）のタプル型 `(int, string)`。
    [[nodiscard]] Type tuple_type(std::span<const Type> elements) const;

    // 指す先の型が pointee の生ポインタ `*T`（is_const なら `*const T`）。
    [[nodiscard]] Type pointer_type(Type pointee, bool is_const) const;

    // 要素の型が element、要素の数が size の固定長の配列 `T[N]`。
    [[nodiscard]] Type array_type(Type element, std::uint64_t size) const;

    // `Mutex<T>` / `Atomic<T>` / `Channel<T>` / `thread.Handle<T>`（kind で選ぶ）の型。
    [[nodiscard]] Type sync_type(TypeKind kind, Type element) const {
        return compound_type(kind, element);
    }

    // ジェネリックな struct / class st に型引数 args を与えた型（`Stack<int>`）。args が
    // st の型引数そのものなら st.type()。
    [[nodiscard]] Type instance_type(const Struct& st, std::span<const Type> args) const;

    // type の中の型引数 params[i] を args[i] に置き換えた型。
    [[nodiscard]] Type substitute(Type type, std::span<const Type> params,
                                  std::span<const Type> args) const;

    // ジェネリックな struct / class のメンバ（フィールドの型、メソッドの戻り値の型など）の型
    // member を、値 receiver（`Stack<int>` の値）から見た型にする（T → int）。
    [[nodiscard]] Type member_type(Type member, Type receiver) const {
        const Struct* st = receiver.as_struct();
        return st == nullptr ? member
                             : substitute(member, receiver_params(receiver), receiver.args());
    }

    // ジェネリックな関数・メソッドの呼び出しなら、関数自身の型引数の値（Function::type_params()
    // の順）。struct の型引数の値は、呼んだ値の型（Type::args()）からわかる。
    [[nodiscard]] std::span<const Type> type_args_of(const ast::CallExpr& expr) const;

    // `Ok(x)` / `Err(e)` なら、そのケース（0 が Ok、1 が Err）。
    [[nodiscard]] std::optional<std::uint32_t> result_case_of(const ast::CallExpr& expr) const;

    // Result のケースのパターン（`Ok(v)` / `Err(e)`）なら、そのケース（0 が Ok、1 が Err）。
    [[nodiscard]] std::optional<std::uint32_t>
    result_pattern_case_of(const ast::Pattern& pattern) const;

    // `T?` の値が要る所に置いた T の式なら、その `T?` の型（T から `T?` へ暗黙に変換する）。
    [[nodiscard]] std::optional<Type> optional_wrap_of(const ast::Expr& expr) const;

    // struct の値を、それが実装した interface の値として使う式なら、その interface の型
    // （値をヒープの箱にコピーして、参照で持つ）。
    [[nodiscard]] std::optional<Type> box_of(const ast::Expr& expr) const;

    // `if (T x = opt)` で使う変数。
    struct IfBinding {
        // 取り出した値の変数（then の中だけで使える）。
        const Variable* var = nullptr;
        // opt を一度だけ評価して入れておく変数。
        const Variable* holder = nullptr;
    };

    [[nodiscard]] const IfBinding* if_binding_of(const ast::IfStmt& stmt) const;

    // `match` で使う変数。
    struct Match {
        // 照合する値を一度だけ評価して入れておく変数。
        const Variable* holder = nullptr;
        // match の値を入れておく変数。文として書いた match と、値が void の match では nullptr。
        const Variable* result = nullptr;
    };

    [[nodiscard]] const Match* match_of(const ast::MatchExpr& expr) const;

    // `x?` の x を一度だけ評価して入れておく変数。
    [[nodiscard]] const Variable* try_holder_of(const ast::TryExpr& expr) const;

    // 値を変数に取り出すパターン（`x`）なら、その変数。
    [[nodiscard]] const Variable* pattern_var_of(const ast::Pattern& pattern) const;

    // enum のケースのパターン（`Circle(r)` / 値を持たないケースの名前 `Red`）なら、そのケース。
    [[nodiscard]] const EnumCase* pattern_case_of(const ast::Pattern& pattern) const;

    // 組み込みの型のメンバの参照（`s.len`）なら、そのメンバ。
    [[nodiscard]] std::optional<BuiltinMember> builtin_member_of(const ast::MemberExpr& expr) const;

    // 標準ライブラリの関数・メソッド（stdlib.hpp）の呼び出しなら、その関数。メソッドなら
    // 受け手（`s.trim()` の s）が最初の引数になる。
    [[nodiscard]] const NativeFunction* native_call_of(const ast::CallExpr& expr) const {
        const auto it = native_calls_.find(&expr);
        return it == native_calls_.end() ? nullptr : it->second;
    }

    // 値を移す（所有権を移す）変数の参照なら true（コピーできない値を、値を受け取る位置で
    // 使ったもの）。
    [[nodiscard]] bool is_move(const ast::NameExpr& expr) const { return moves_.contains(&expr); }

    // 型 type の値をコピーできるなら true。`unique struct` と、その List はコピーできない
    // （unique struct を値として持つ struct は unique struct でなければならない）。
    [[nodiscard]] static bool is_copyable(Type type);

    // タプルの要素 `t.0` なら、要素の位置。
    [[nodiscard]] std::optional<std::uint32_t> tuple_field_of(const ast::MemberExpr& expr) const {
        const auto it = tuple_fields_.find(&expr);
        return it == tuple_fields_.end() ? std::nullopt : std::optional{it->second};
    }

    // ラムダの引数・キャプチャ。
    struct Lambda {
        // 引数（ラムダを書いた関数の Variable。書かれた順）。
        std::vector<const Variable*> params;

        // 外側の変数で、ラムダの中で使うもの（現れた順）。by_ref なら `[ref x]` で書いたもの
        // （変数そのものを共有する）。そうでなければ値をコピーする（値型は読み取り専用、参照型
        // は同じオブジェクトを指す）。
        struct Capture {
            const Variable* var = nullptr;
            bool by_ref = false;
            // コピーできない値の所有権をラムダに移してキャプチャするなら true。
            bool owns = false;
        };

        std::vector<Capture> captures;
        // メソッドの中で、自身（this）を使うなら true。
        bool captures_this = false;
    };

    [[nodiscard]] const Lambda* lambda_of(const ast::LambdaExpr& expr) const;

    // 組み込みの型の値を作る・std.thread の関数を呼ぶ式なら、その種類。
    [[nodiscard]] std::optional<ThreadCall> thread_call_of(const ast::CallExpr& expr) const {
        const auto it = thread_calls_.find(&expr);
        return it == thread_calls_.end() ? std::nullopt : std::optional{it->second};
    }

    // 関数型の値を呼ぶ呼び出し（`f(1)` の f が変数・フィールドなど）なら true。
    [[nodiscard]] bool is_value_call(const ast::CallExpr& expr) const {
        return value_calls_.contains(&expr);
    }

    // 関数・メソッドの呼び出しで、引数ごとに渡した値（CallExpr::args() の位置）。
    // std::nullopt ならデフォルト引数を使う。関数・メソッドの呼び出しでなければ空。
    [[nodiscard]] std::span<const std::optional<std::uint32_t>>
    call_args_of(const ast::CallExpr& expr) const;

    // 型の書き方（NamedTypeExpr / GenericTypeExpr）の名前が指す struct / enum（LSP の定義へ移動・
    // 参照・リネームで使う）。組み込みの型・型引数・見つからなかった名前なら nullopt。
    [[nodiscard]] std::optional<Symbol> type_symbol_of(const ast::TypeExpr& type) const {
        const auto it = type_symbols_.find(&type);
        return it == type_symbols_.end() ? std::nullopt : std::optional{it->second};
    }

private:
    friend class Analyzer;

    // receiver の型の struct / class の型引数（ジェネリックでなければ空）。
    [[nodiscard]] static std::span<const Type> receiver_params(Type receiver);

    std::unordered_map<const ast::CallExpr*, std::vector<std::optional<std::uint32_t>>> call_args_;
    std::unordered_map<const ast::CallExpr*, std::vector<Type>> call_type_args_;
    std::unordered_map<const ast::LambdaExpr*, Lambda> lambdas_;
    std::unordered_set<const ast::CallExpr*> value_calls_;
    std::unordered_map<const ast::CallExpr*, ThreadCall> thread_calls_;
    std::unordered_map<const ast::Expr*, Type> c_callbacks_;
    // function_type() が作った TypeNode（戻り値の型・引数の型 → TypeNode）。
    mutable std::map<std::vector<std::pair<TypeKind, const TypeNode*>>, const TypeNode*>
        function_types_;
    // array_type() が作った TypeNode（要素の型と数 → TypeNode）。
    mutable std::map<std::tuple<TypeKind, const TypeNode*, std::uint64_t>, const TypeNode*>
        array_types_;
    // tuple_type() が作った TypeNode（要素の型 → TypeNode）。
    mutable std::map<std::vector<std::pair<TypeKind, const TypeNode*>>, const TypeNode*>
        tuple_types_;
    std::unordered_map<const ast::MemberExpr*, std::uint32_t> tuple_fields_;
    std::unordered_set<const ast::NameExpr*> moves_;
    // instance_type() が作った TypeNode（struct と型引数 → TypeNode）。
    mutable std::map<std::pair<const Struct*, std::vector<std::pair<TypeKind, const TypeNode*>>>,
                     const TypeNode*>
        instance_types_;
    std::unordered_map<const ast::CallExpr*, Construction> constructions_;
    std::unordered_map<const ast::CallExpr*, Construction> super_calls_;
    std::unordered_map<const ast::MemberExpr*, BuiltinMember> builtin_members_;
    std::unordered_map<const ast::CallExpr*, const NativeFunction*> native_calls_;
    std::unordered_map<const ast::ForInStmt*, ForInVariables> for_ins_;
    std::unordered_map<const ast::IfStmt*, IfBinding> if_bindings_;
    std::unordered_map<const ast::MatchExpr*, Match> matches_;
    std::unordered_map<const ast::TryExpr*, const Variable*> try_holders_;
    std::unordered_map<const ast::Pattern*, const Variable*> pattern_vars_;
    std::unordered_map<const ast::Pattern*, const EnumCase*> pattern_cases_;
    std::unordered_map<const ast::CallExpr*, std::uint32_t> result_cases_;
    std::unordered_map<const ast::Pattern*, std::uint32_t> result_pattern_cases_;
    std::unordered_map<const ast::Expr*, Type> optional_wraps_;
    std::unordered_map<const ast::Expr*, Type> boxes_;
    // list_type() / optional_type() が作った TypeNode
    // （中の型の TypeNode → 種類の組 → List / Optional の TypeNode）。
    mutable std::vector<std::unique_ptr<TypeNode>> list_nodes_;
    mutable std::unordered_map<const TypeNode*, std::unordered_map<std::uint16_t, const TypeNode*>>
        list_types_;

    // map_type() が作った TypeNode（キーの型・値の型 → Map の TypeNode）。
    mutable std::map<std::tuple<TypeKind, const TypeNode*, TypeKind, const TypeNode*>,
                     const TypeNode*>
        map_types_;
    // result_type() が作った TypeNode（成功の値の型・エラーの値の型 → Result の TypeNode）。
    mutable std::map<std::tuple<TypeKind, const TypeNode*, TypeKind, const TypeNode*>,
                     const TypeNode*>
        result_types_;

    [[nodiscard]] Type compound_type(TypeKind kind, Type element, bool flag = false) const;
    std::vector<std::unique_ptr<Function>> functions_;
    std::vector<std::unique_ptr<Variable>> variables_;
    std::unordered_map<std::string_view, const Function*> functions_by_name_;
    std::unordered_map<const ast::FunctionDecl*, const Function*> function_decls_;
    std::unordered_map<const ast::Expr*, Type> expr_types_;
    std::unordered_map<const ast::NameExpr*, Symbol> symbols_;
    std::unordered_map<const ast::VarDeclStmt*, const Variable*> var_decls_;
    std::unordered_map<const ast::CallExpr*, Type> conversions_;
    std::vector<std::unique_ptr<Struct>> structs_;
    std::vector<std::unique_ptr<Enum>> enums_;
    std::unordered_map<const ast::Expr*, const EnumCase*> enum_cases_;
    std::unordered_map<const ast::MemberExpr*, Member> members_;
    std::unordered_map<const ast::Expr*, const Function*> operators_;
    std::unordered_map<const ast::StructLiteralExpr*, std::vector<const Field*>> literal_fields_;
    std::unordered_map<const ast::TypeExpr*, Symbol> type_symbols_;
    std::vector<std::vector<std::string>> module_paths_;
    std::vector<std::vector<std::uint32_t>> module_imports_;
    std::vector<std::vector<std::string>> module_cpp_includes_;
};

// プログラムを作るモジュール 1 つ（1 つのソースファイル。docs/spec.md §10）。
// import の行き先（ドライバが決めたもの）。
struct ImportTarget {
    // import するモジュール（analyze に渡す modules の添字）。見つからなければ nullopt。
    std::optional<std::uint32_t> module;
    // 見つからなかったとき、モジュールを置くはずのファイル（E0013 の説明に使う）。
    std::string expected_file;
};

struct ModuleInput {
    const ast::File* file = nullptr;
    // モジュールのパス（`geometry.vec` なら {"geometry", "vec"}）。入口のモジュールは空。
    // 依存するパッケージのモジュールは、パッケージの名前で始まる（`mathlib.vec`）。生成する
    // C++ の名前に使うので、プログラムの中で重ならないこと。
    std::vector<std::string> path;
    // file->imports と同じ順の、import の行き先。空なら、import に書いたパスと同じ path の
    // モジュールを探す（パッケージが 1 つのとき）。
    std::vector<ImportTarget> imports;
};

// プログラム（modules。先頭が入口のモジュール）を意味解析する。エラーがあっても、調べられた
// ところまでの結果を返す（エラーの有無は diagnostics で確かめる）。
//
// モジュールの規則（docs/spec.md §10）:
//   - トップレベルの宣言は、`public` を付けたものだけがほかのモジュールから見える。
//   - `import a.b;` の後は `b.Name` で a.b の公開された名前を使える（構文解析が `b.Name` を
//     1 つの名前にまとめてある）。`import a.b { X, Y };` は X, Y をそのまま使えるようにする。
//   - import したモジュールが modules になければ E0013。
[[nodiscard]] Analysis analyze(std::span<const ModuleInput> modules,
                               diag::DiagnosticEngine& diagnostics);

// 組み込みの型のメンバ（`s.len`、`xs.push` など）の名前 1 つ。
struct BuiltinMemberName {
    std::string_view name;
    // メソッドなら true（false なら値として読むメンバ）。
    bool is_method = false;
};

// 型 object の値に使える組み込みのメンバ（表の順。LSP の補完で使う）。標準ライブラリの
// メソッド（stdlib.hpp の native_functions()）は含まない。
[[nodiscard]] std::vector<BuiltinMemberName> builtin_member_names(Type object);

// file だけのプログラム（入口のモジュール 1 つ）を意味解析する。
[[nodiscard]] Analysis analyze(const ast::File& file, diag::DiagnosticEngine& diagnostics);

} // namespace kirx::sema
