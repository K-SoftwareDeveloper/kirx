#include "diag/code.hpp"

#include <array>
#include <cstddef>

namespace kirx::diag {

namespace {

constexpr std::array kCodes{
    CodeInfo{
        .code = Code::CannotReadFile,
        .id = "E0001",
        .summary = "ソースファイルを読み込めない",
    },
    CodeInfo{
        .code = Code::InvalidUtf8,
        .id = "E0002",
        .summary = "ソースファイルが UTF-8 として正しくない",
    },
    CodeInfo{
        .code = Code::MissingMain,
        .id = "E0003",
        .summary = "入口の main 関数がない",
    },
    CodeInfo{
        .code = Code::InvalidMain,
        .id = "E0004",
        .summary = "main 関数の形が入口として正しくない",
    },
    CodeInfo{
        .code = Code::CxxCompilerNotFound,
        .id = "E0005",
        .summary = "C++ コンパイラが見つからない",
    },
    CodeInfo{
        .code = Code::CxxCompileFailed,
        .id = "E0006",
        .summary = "生成した C++ のコンパイルに失敗した（kirx の内部エラー）",
    },
    CodeInfo{
        .code = Code::RuntimeNotFound,
        .id = "E0007",
        .summary = "kirx のランタイムライブラリが見つからない",
    },
    CodeInfo{
        .code = Code::CannotWriteFile,
        .id = "E0008",
        .summary = "ファイルを書き込めない",
    },
    CodeInfo{
        .code = Code::CannotRunProgram,
        .id = "E0009",
        .summary = "ビルドしたプログラムを起動できない",
    },
    CodeInfo{
        .code = Code::InvalidManifest,
        .id = "E0010",
        .summary = "kirx.toml の書き方が正しくない",
    },
    CodeInfo{
        .code = Code::ManifestNotFound,
        .id = "E0011",
        .summary = "kirx.toml が見つからない",
    },
    CodeInfo{
        .code = Code::CannotCreateProject,
        .id = "E0012",
        .summary = "プロジェクトを作れない",
    },
    CodeInfo{
        .code = Code::ModuleNotFound,
        .id = "E0013",
        .summary = "import したモジュールが見つからない",
    },
    CodeInfo{
        .code = Code::ImportCycle,
        .id = "E0014",
        .summary = "モジュールの import が循環している",
    },
    CodeInfo{
        .code = Code::BuildToolNotFound,
        .id = "E0015",
        .summary = "ビルドに使う道具（CMake・Ninja など）が見つからない",
    },
    CodeInfo{
        .code = Code::BuildFailed,
        .id = "E0016",
        .summary = "生成した C++ のビルドに失敗した（kirx の内部エラー）",
    },
    CodeInfo{
        .code = Code::DependencyFailed,
        .id = "E0017",
        .summary = "依存パッケージを取得できない",
    },
    CodeInfo{
        .code = Code::FormatFailed,
        .id = "E0018",
        .summary = "整形するとトークンが変わってしまう（kirx の内部エラー）",
    },
    CodeInfo{
        .code = Code::NotFormatted,
        .id = "E0019",
        .summary = "整形されていないファイルがある（`kirx fmt --check`）",
    },
    CodeInfo{
        .code = Code::CppDependencyFailed,
        .id = "E0020",
        .summary = "C/C++ ライブラリ（vcpkg）を用意できない",
    },
    CodeInfo{
        .code = Code::BindgenFailed,
        .id = "E0021",
        .summary = "`kirx bindgen` が C のヘッダを読めない",
    },
    CodeInfo{
        .code = Code::UpdateFailed,
        .id = "E0022",
        .summary = "`kirx update` を始められない",
    },
    CodeInfo{
        .code = Code::UnexpectedCharacter,
        .id = "E0100",
        .summary = "ソースコードに使えない文字がある",
    },
    CodeInfo{
        .code = Code::UnterminatedBlockComment,
        .id = "E0101",
        .summary = "ブロックコメント `/* */` が閉じていない",
    },
    CodeInfo{
        .code = Code::UnterminatedString,
        .id = "E0102",
        .summary = "文字列リテラルが閉じていない",
    },
    CodeInfo{
        .code = Code::InvalidEscape,
        .id = "E0103",
        .summary = "文字列リテラルのエスケープが正しくない",
    },
    CodeInfo{
        .code = Code::InvalidNumber,
        .id = "E0104",
        .summary = "数値リテラルの書き方が正しくない",
    },
    CodeInfo{
        .code = Code::InvalidNumericSuffix,
        .id = "E0105",
        .summary = "数値リテラルの型サフィックスが正しくない",
    },
    CodeInfo{
        .code = Code::NumberTooLarge,
        .id = "E0106",
        .summary = "数値リテラルの値が大きすぎる",
    },
    CodeInfo{
        .code = Code::UnsupportedLiteral,
        .id = "E0107",
        .summary = "まだ対応していないリテラル",
    },
    CodeInfo{
        .code = Code::InvalidCharLiteral,
        .id = "E0108",
        .summary = "文字リテラルの中身が 1 文字ではない",
    },
    CodeInfo{
        .code = Code::InvalidFormatSpec,
        .id = "E0109",
        .summary = "文字列補間の書式指定が正しくない",
    },
    CodeInfo{
        .code = Code::ExpectedToken,
        .id = "E0200",
        .summary = "必要な記号・識別子がない（`;` や `)` の書き忘れなど）",
    },
    CodeInfo{
        .code = Code::ExpectedExpression,
        .id = "E0201",
        .summary = "式が必要なところに式がない",
    },
    CodeInfo{
        .code = Code::ExpectedType,
        .id = "E0202",
        .summary = "型が必要なところに型がない",
    },
    CodeInfo{
        .code = Code::ExpectedDeclaration,
        .id = "E0203",
        .summary = "ファイルのトップレベルに宣言以外のものがある",
    },
    CodeInfo{
        .code = Code::UnsupportedSyntax,
        .id = "E0204",
        .summary = "まだ対応していない構文",
    },
    CodeInfo{
        .code = Code::UndefinedName,
        .id = "E0300",
        .summary = "名前が見つからない（宣言していない変数・関数）",
    },
    CodeInfo{
        .code = Code::DuplicateDefinition,
        .id = "E0301",
        .summary = "同じスコープで同じ名前を 2 回宣言している",
    },
    CodeInfo{
        .code = Code::UnknownType,
        .id = "E0302",
        .summary = "型の名前が見つからない",
    },
    CodeInfo{
        .code = Code::TypeMismatch,
        .id = "E0303",
        .summary = "型が一致しない（暗黙の型変換はしない）",
    },
    CodeInfo{
        .code = Code::InvalidOperandType,
        .id = "E0304",
        .summary = "演算子や組み込み関数に使えない型の値を渡している",
    },
    CodeInfo{
        .code = Code::IntegerOutOfRange,
        .id = "E0305",
        .summary = "整数リテラルの値が型の範囲に収まらない",
    },
    CodeInfo{
        .code = Code::NotCallable,
        .id = "E0306",
        .summary = "関数でないものを呼び出している",
    },
    CodeInfo{
        .code = Code::ArgumentCountMismatch,
        .id = "E0307",
        .summary = "関数呼び出しの引数の数が合わない",
    },
    CodeInfo{
        .code = Code::InvalidAssignmentTarget,
        .id = "E0308",
        .summary = "代入できない式に代入している",
    },
    CodeInfo{
        .code = Code::AssignToReadOnly,
        .id = "E0309",
        .summary = "読み取り専用の変数（引数など）を書き換えている",
    },
    CodeInfo{
        .code = Code::UninitializedVariable,
        .id = "E0310",
        .summary = "初期化されていない変数を読んでいる",
    },
    CodeInfo{
        .code = Code::MissingReturn,
        .id = "E0311",
        .summary = "値を返さずに関数の終わりに達することがある",
    },
    CodeInfo{
        .code = Code::InvalidReturn,
        .id = "E0312",
        .summary = "`return` の値の有無が関数の戻り値の型と合わない",
    },
    CodeInfo{
        .code = Code::JumpOutsideLoop,
        .id = "E0313",
        .summary = "ループの外で `break` / `continue` を使っている",
    },
    CodeInfo{
        .code = Code::InvalidVoidType,
        .id = "E0314",
        .summary = "`void` 型の変数・引数を宣言している",
    },
    CodeInfo{
        .code = Code::FunctionAsValue,
        .id = "E0315",
        .summary = "関数を値として使っている",
    },
    CodeInfo{
        .code = Code::UnsupportedFeature,
        .id = "E0316",
        .summary = "まだ対応していない型・機能（浮動小数など）",
    },
    CodeInfo{
        .code = Code::InvalidConversion,
        .id = "E0317",
        .summary = "その型どうしは変換できない",
    },
    CodeInfo{
        .code = Code::FloatOutOfRange,
        .id = "E0318",
        .summary = "浮動小数リテラルの値が型の範囲に収まらない",
    },
    CodeInfo{
        .code = Code::ConstWithoutInitializer,
        .id = "E0319",
        .summary = "const 変数に初期値がない",
    },
    CodeInfo{
        .code = Code::MissingStaticInitializer,
        .id = "E0320",
        .summary = "static フィールドに初期値がない",
    },
    CodeInfo{
        .code = Code::TypeAsValue,
        .id = "E0321",
        .summary = "型を値として使っている",
    },
    CodeInfo{
        .code = Code::NoSuchMember,
        .id = "E0322",
        .summary = "その名前のメンバがない",
    },
    CodeInfo{
        .code = Code::ThisOutsideMethod,
        .id = "E0323",
        .summary = "メソッドの外で this やフィールドを使っている",
    },
    CodeInfo{
        .code = Code::InvalidStructLiteral,
        .id = "E0324",
        .summary = "struct のリテラルが正しくない",
    },
    CodeInfo{
        .code = Code::InvalidModifier,
        .id = "E0325",
        .summary = "その宣言には付けられない修飾子がある",
    },
    CodeInfo{
        .code = Code::RecursiveStruct,
        .id = "E0326",
        .summary = "struct が自分自身を値として含んでいる",
    },
    CodeInfo{
        .code = Code::StaticMemberMismatch,
        .id = "E0327",
        .summary = "static メンバとインスタンスのメンバの使い方を取り違えている",
    },
    CodeInfo{
        .code = Code::InvalidOperatorDecl,
        .id = "E0328",
        .summary = "演算子オーバーロードの宣言が正しくない",
    },
    CodeInfo{
        .code = Code::InvalidDefaultParam,
        .id = "E0329",
        .summary = "デフォルト引数の書き方が正しくない",
    },
    CodeInfo{
        .code = Code::InvalidNamedArgument,
        .id = "E0330",
        .summary = "名前付き引数の使い方が正しくない",
    },
    CodeInfo{
        .code = Code::NoMatchingOverload,
        .id = "E0331",
        .summary = "引数に合うオーバーロードがない",
    },
    CodeInfo{
        .code = Code::AmbiguousCall,
        .id = "E0332",
        .summary = "どのオーバーロードを呼ぶか決められない",
    },
    CodeInfo{
        .code = Code::InvalidRefArgument,
        .id = "E0333",
        .summary = "ref 引数の渡し方が正しくない",
    },
    CodeInfo{
        .code = Code::InvalidInterpolation,
        .id = "E0334",
        .summary = "文字列補間に使えない型の値",
    },
    CodeInfo{
        .code = Code::CannotInferType,
        .id = "E0335",
        .summary = "型を決められない",
    },
    CodeInfo{
        .code = Code::InvalidDefer,
        .id = "E0336",
        .summary = "defer の書き方が正しくない",
    },
    CodeInfo{
        .code = Code::InaccessibleMember,
        .id = "E0337",
        .summary = "private / protected のメンバを外から使っている",
    },
    CodeInfo{
        .code = Code::InvalidConstructor,
        .id = "E0338",
        .summary = "コンストラクタ・デストラクタの書き方や使い方が正しくない",
    },
    CodeInfo{
        .code = Code::UninitializedField,
        .id = "E0339",
        .summary = "参照型のフィールドを初期化していない",
    },
    CodeInfo{
        .code = Code::InvalidWeak,
        .id = "E0340",
        .summary = "weak の使い方が正しくない",
    },
    CodeInfo{
        .code = Code::InvalidInheritance,
        .id = "E0341",
        .summary = "継承の仕方が正しくない",
    },
    CodeInfo{
        .code = Code::InvalidOverride,
        .id = "E0342",
        .summary = "virtual / override の使い方が正しくない",
    },
    CodeInfo{
        .code = Code::InvalidInterface,
        .id = "E0343",
        .summary = "interface の書き方や使い方が正しくない",
    },
    CodeInfo{
        .code = Code::MissingInterfaceMethod,
        .id = "E0344",
        .summary = "interface のメソッドを実装していない",
    },
    CodeInfo{
        .code = Code::InvalidKeyType,
        .id = "E0345",
        .summary = "辞書のキー・集合の要素にできない型",
    },
    CodeInfo{
        .code = Code::InvalidEnum,
        .id = "E0346",
        .summary = "enum の書き方が正しくない",
    },
    CodeInfo{
        .code = Code::InvalidPattern,
        .id = "E0347",
        .summary = "パターンが照合する値の型に合わない",
    },
    CodeInfo{
        .code = Code::NonExhaustiveMatch,
        .id = "E0348",
        .summary = "match がすべての場合を網羅していない",
    },
    CodeInfo{
        .code = Code::InvalidMatchArm,
        .id = "E0349",
        .summary = "match の腕の書き方が正しくない",
    },
    CodeInfo{
        .code = Code::InvalidTry,
        .id = "E0350",
        .summary = "`?` をここでは使えない",
    },
    CodeInfo{
        .code = Code::InvalidGeneric,
        .id = "E0351",
        .summary = "ジェネリクスの型引数の書き方・使い方が正しくない",
    },
    CodeInfo{
        .code = Code::UnsatisfiedConstraint,
        .id = "E0352",
        .summary = "型引数の値が制約を満たさない",
    },
    CodeInfo{
        .code = Code::InvalidLambda,
        .id = "E0353",
        .summary = "ラムダ・関数型の値の使い方が正しくない",
    },
    CodeInfo{
        .code = Code::InvalidCapture,
        .id = "E0354",
        .summary = "ラムダの `[ref x]` のキャプチャが正しくない",
    },
    CodeInfo{
        .code = Code::EscapingValue,
        .id = "E0355",
        .summary = "関数の外に持ち出せないラムダ・関数型の引数を持ち出している",
    },
    CodeInfo{
        .code = Code::MovedValue,
        .id = "E0356",
        .summary = "所有権を移した後の変数を使っている",
    },
    CodeInfo{
        .code = Code::NotCopyable,
        .id = "E0357",
        .summary = "コピーできない値（`unique struct` など）をコピーしている",
    },
    CodeInfo{
        .code = Code::NotPublic,
        .id = "E0358",
        .summary = "ほかのモジュールの、`public` を付けていない宣言を使っている",
    },
    CodeInfo{
        .code = Code::RequiresUnsafe,
        .id = "E0359",
        .summary = "`unsafe` の中でしか使えない操作を、`unsafe` の外で使っている",
    },
    CodeInfo{
        .code = Code::InvalidPointer,
        .id = "E0360",
        .summary = "生ポインタの使い方が正しくない",
    },
    CodeInfo{
        .code = Code::InvalidExternCpp,
        .id = "E0361",
        .summary = "`extern cpp` の宣言が正しくない",
    },
    CodeInfo{
        .code = Code::NotSendable,
        .id = "E0362",
        .summary = "別のスレッドに渡せない値を、別のスレッドに渡している",
    },
    CodeInfo{
        .code = Code::InvalidSharedClass,
        .id = "E0363",
        .summary = "`shared class` の宣言が正しくない（スレッドの間で安全でないフィールドなど）",
    },
    CodeInfo{
        .code = Code::HeapAllocation,
        .id = "E0364",
        .summary = "`noalloc` 関数でヒープ確保の可能性がある",
    },
    CodeInfo{
        .code = Code::UnreachablePattern,
        .id = "W0001",
        .summary = "前の腕がすべて受け取るので、到達しない match の腕",
    },
    CodeInfo{
        .code = Code::UnusedResult,
        .id = "W0002",
        .summary = "`Result` の値を使っていない",
    },
    CodeInfo{
        .code = Code::UnusedValue,
        .id = "W0003",
        .summary = "新しい値を返すだけのメソッド（`map` など）の結果を使っていない",
    },
    CodeInfo{
        .code = Code::LargeCopy,
        .id = "W0004",
        .summary = "大きな値を暗黙にコピーしている",
    },
};

// 表の i 番目が Code の値 i に当たること（code_info() が添字で引くため）
consteval bool table_matches_enum() {
    for (std::size_t i = 0; i < kCodes.size(); ++i) {
        if (static_cast<std::size_t>(kCodes.at(i).code) != i) {
            return false;
        }
    }
    return true;
}

static_assert(table_matches_enum(), "kCodes は Code と同じ順で並べること");

consteval bool ids_are_unique() {
    for (std::size_t i = 0; i < kCodes.size(); ++i) {
        for (std::size_t j = i + 1; j < kCodes.size(); ++j) {
            if (kCodes.at(i).id == kCodes.at(j).id) {
                return false;
            }
        }
    }
    return true;
}

static_assert(ids_are_unique(), "エラーコードの文字列が重複している");

} // namespace

const CodeInfo& code_info(Code code) {
    return kCodes.at(static_cast<std::size_t>(code));
}

std::span<const CodeInfo> all_codes() {
    return kCodes;
}

} // namespace kirx::diag
