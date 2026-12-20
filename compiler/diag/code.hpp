#pragma once

// エラーコード（`error[E0001]` の `E0001` の部分）。
//
// - エラーは `E` + 4 桁、警告は `W` + 4 桁。
// - 番号は段階ごとにまとめて振る。
//     E0001〜E0099  ソースファイルの読み込み・ドライバ
//     E0100〜E0199  字句解析
//     E0200〜E0299  構文解析
//     E0300〜       意味解析
// - 一度使った番号は、そのエラーを廃止しても別の意味に使い回さない
//   （スナップショットテストの `// expect-error:` や、利用者の検索が壊れないように）。
//
// コードを追加するときは、Code に値を足し、code.cpp の表にも同じ順で 1 行足す。

#include <cstdint>
#include <span>
#include <string_view>

namespace kirx::diag {

// コードは数百個まで増えうるので 16 ビットにしておく
enum class Code : std::uint16_t { // NOLINT(performance-enum-size)
    CannotReadFile,               // E0001
    InvalidUtf8,                  // E0002
    MissingMain,                  // E0003
    InvalidMain,                  // E0004
    CxxCompilerNotFound,          // E0005
    CxxCompileFailed,             // E0006
    RuntimeNotFound,              // E0007
    CannotWriteFile,              // E0008
    CannotRunProgram,             // E0009
    InvalidManifest,              // E0010
    ManifestNotFound,             // E0011
    CannotCreateProject,          // E0012
    ModuleNotFound,               // E0013
    ImportCycle,                  // E0014
    BuildToolNotFound,            // E0015
    BuildFailed,                  // E0016
    DependencyFailed,             // E0017
    FormatFailed,                 // E0018
    NotFormatted,                 // E0019
    CppDependencyFailed,          // E0020
    BindgenFailed,                // E0021
    UpdateFailed,                 // E0022

    // 字句解析
    UnexpectedCharacter,      // E0100
    UnterminatedBlockComment, // E0101
    UnterminatedString,       // E0102
    InvalidEscape,            // E0103
    InvalidNumber,            // E0104
    InvalidNumericSuffix,     // E0105
    NumberTooLarge,           // E0106
    UnsupportedLiteral,       // E0107
    InvalidCharLiteral,       // E0108
    InvalidFormatSpec,        // E0109

    // 構文解析
    ExpectedToken,       // E0200
    ExpectedExpression,  // E0201
    ExpectedType,        // E0202
    ExpectedDeclaration, // E0203
    UnsupportedSyntax,   // E0204

    // 意味解析
    UndefinedName,            // E0300
    DuplicateDefinition,      // E0301
    UnknownType,              // E0302
    TypeMismatch,             // E0303
    InvalidOperandType,       // E0304
    IntegerOutOfRange,        // E0305
    NotCallable,              // E0306
    ArgumentCountMismatch,    // E0307
    InvalidAssignmentTarget,  // E0308
    AssignToReadOnly,         // E0309
    UninitializedVariable,    // E0310
    MissingReturn,            // E0311
    InvalidReturn,            // E0312
    JumpOutsideLoop,          // E0313
    InvalidVoidType,          // E0314
    FunctionAsValue,          // E0315
    UnsupportedFeature,       // E0316
    InvalidConversion,        // E0317
    FloatOutOfRange,          // E0318
    ConstWithoutInitializer,  // E0319
    MissingStaticInitializer, // E0320
    TypeAsValue,              // E0321
    NoSuchMember,             // E0322
    ThisOutsideMethod,        // E0323
    InvalidStructLiteral,     // E0324
    InvalidModifier,          // E0325
    RecursiveStruct,          // E0326
    StaticMemberMismatch,     // E0327
    InvalidOperatorDecl,      // E0328
    InvalidDefaultParam,      // E0329
    InvalidNamedArgument,     // E0330
    NoMatchingOverload,       // E0331
    AmbiguousCall,            // E0332
    InvalidRefArgument,       // E0333
    InvalidInterpolation,     // E0334
    CannotInferType,          // E0335
    InvalidDefer,             // E0336
    InaccessibleMember,       // E0337
    InvalidConstructor,       // E0338
    UninitializedField,       // E0339
    InvalidWeak,              // E0340
    InvalidInheritance,       // E0341
    InvalidOverride,          // E0342
    InvalidInterface,         // E0343
    MissingInterfaceMethod,   // E0344
    InvalidKeyType,           // E0345
    InvalidEnum,              // E0346
    InvalidPattern,           // E0347
    NonExhaustiveMatch,       // E0348
    InvalidMatchArm,          // E0349
    InvalidTry,               // E0350
    InvalidGeneric,           // E0351
    UnsatisfiedConstraint,    // E0352
    InvalidLambda,            // E0353
    InvalidCapture,           // E0354
    EscapingValue,            // E0355
    MovedValue,               // E0356
    NotCopyable,              // E0357
    NotPublic,                // E0358
    RequiresUnsafe,           // E0359
    InvalidPointer,           // E0360
    InvalidExternCpp,         // E0361
    NotSendable,              // E0362
    InvalidSharedClass,       // E0363
    HeapAllocation,           // E0364

    // 警告
    UnreachablePattern, // W0001
    UnusedResult,       // W0002
    UnusedValue,        // W0003
    LargeCopy,          // W0004
};

struct CodeInfo {
    Code code;
    // "E0001" のような、表示と検索に使う文字列。
    std::string_view id;
    // 何のエラーかの短い説明（一覧や将来の `kirx explain` 用。メッセージそのものではない）。
    std::string_view summary;
};

[[nodiscard]] const CodeInfo& code_info(Code code);

[[nodiscard]] inline std::string_view code_id(Code code) {
    return code_info(code).id;
}

// 登録されているすべてのコード（Code の値の順）。
[[nodiscard]] std::span<const CodeInfo> all_codes();

} // namespace kirx::diag
