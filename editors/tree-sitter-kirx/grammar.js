/**
 * @file kirx の tree-sitter 文法
 * @license MIT OR Apache-2.0
 *
 * コンパイラの構文解析（compiler/parser/parser.cpp）と同じ形を目指す。エディタの色付け・
 * 折りたたみ・字下げ・選択範囲に使うためのもので、エラーの検査はコンパイラ（`kirx lsp`）がする。
 *
 * 字句の規則は docs/spec.md §3。入れ子にできるブロックコメントは外部スキャナ（src/scanner.c）
 * で読む。
 */

/// <reference types="tree-sitter-cli/dsl" />
// @ts-check

// 演算子の優先順位（compiler/parser/parser.cpp の Prec と同じ順。大きいほど強い）。
const PREC = {
  assign: 1,
  coalesce: 2,
  logical_or: 3,
  logical_and: 4,
  bit_or: 5,
  bit_xor: 6,
  bit_and: 7,
  equality: 8,
  relational: 9,
  shift: 10,
  additive: 11,
  multiplicative: 12,
  unary: 13,
  postfix: 14,
};

const NUMERIC_SUFFIX = /(i8|i16|i32|i64|isize|u8|u16|u32|u64|usize|f32|f64)/;

module.exports = grammar({
  name: 'kirx',

  word: $ => $.identifier,

  extras: $ => [/\s/, $.line_comment, $.block_comment],

  externals: $ => [$.block_comment],

  supertypes: $ => [$._expression, $._statement, $._type, $._pattern, $._declaration],

  conflicts: $ => [
    // `Foo x;`（変数の宣言）と `Foo`（式）、`List<int> xs` と `a < b > c` など、型と式の見分け
    [$._type_name, $._primary_expression],
    [$._type_name, $._primary_expression, $.generic_name],
    [$._primary_expression, $.generic_name],
    [$.scoped_type_identifier, $._primary_expression],
    // `(x) => ...`（ラムダ）と `(x)`（括弧の式）
    [$._type_name, $._primary_expression, $.lambda_parameter],
    [$.lambda_parameter, $._primary_expression],
    // `Red`（値を持たないケース）と `x`（値を取り出す名前）
    [$.case_pattern, $.name_pattern],
  ],

  rules: {
    source_file: $ => repeat(choice($.import_declaration, $.cpp_import, $._declaration)),

    // --- import ---------------------------------------------------------------------------

    import_declaration: $ => seq(
      'import',
      field('path', $.module_path),
      optional(field('names', $.import_list)),
      ';',
    ),

    module_path: $ => sep1($.identifier, '.'),

    import_list: $ => seq('{', commaSep($.identifier), optional(','), '}'),

    cpp_import: $ => seq('import', 'cpp', field('header', $.string_literal), ';'),

    // --- 宣言 -------------------------------------------------------------------------------

    _declaration: $ => choice(
      $.function_declaration,
      $.struct_declaration,
      $.enum_declaration,
      $.extern_block,
    ),

    visibility: _ => 'public',

    function_declaration: $ => seq(
      optional($.visibility),
      optional('unsafe'),
      $._function_rest,
    ),

    _function_rest: $ => seq(
      field('return_type', $._type),
      field('name', $.identifier),
      optional(field('type_parameters', $.type_parameters)),
      field('parameters', $.parameter_list),
      optional('const'),
      optional('noalloc'),
      $._function_body,
    ),

    _function_body: $ => choice(
      field('body', $.block),
      seq('=>', field('body', $._expression), ';'),
      ';',
    ),

    type_parameters: $ => seq('<', commaSep1($.type_parameter), '>'),

    type_parameter: $ => seq(
      field('name', $.identifier),
      optional(seq(':', sep1(field('constraint', $._type_name), '+'))),
    ),

    parameter_list: $ => seq('(', commaSep($.parameter), optional(','), ')'),

    parameter: $ => seq(
      optional(choice('ref', seq('const', 'ref'), 'escaping')),
      field('type', $._type),
      field('name', $.identifier),
      optional(seq('=', field('default', $._expression))),
    ),

    struct_declaration: $ => seq(
      optional($.visibility),
      optional('shared'),
      optional('unique'),
      choice('struct', 'class', 'interface'),
      field('name', $.identifier),
      optional(field('type_parameters', $.type_parameters)),
      optional(seq(':', commaSep1(field('base', $._type_name)))),
      field('body', $.member_list),
      optional(';'),
    ),

    member_list: $ => seq(
      '{',
      repeat(choice(
        $.field_declaration,
        $.method_declaration,
        $.constructor_declaration,
        $.destructor_declaration,
      )),
      '}',
    ),

    access_modifier: _ => choice('public', 'private', 'protected'),

    _member_modifier: $ => choice(
      $.access_modifier,
      'virtual',
      'override',
      'static',
      'const',
      'unsafe',
      'weak',
    ),

    field_declaration: $ => seq(
      repeat($._member_modifier),
      field('type', $._type),
      field('name', $.identifier),
      optional(seq('=', field('default', $._expression))),
      ';',
    ),

    method_declaration: $ => seq(
      repeat($._member_modifier),
      field('return_type', $._type),
      field('name', choice($.identifier, $.operator_name)),
      optional(field('type_parameters', $.type_parameters)),
      field('parameters', $.parameter_list),
      optional('const'),
      optional('noalloc'),
      $._function_body,
    ),

    operator_name: _ => seq(
      'operator',
      choice('+', '-', '*', '/', '%', '==', '!=', '<', '<=', '>', '>='),
    ),

    constructor_declaration: $ => seq(
      repeat($._member_modifier),
      field('name', $.identifier),
      field('parameters', $.parameter_list),
      $._function_body,
    ),

    destructor_declaration: $ => seq(
      repeat($._member_modifier),
      '~',
      field('name', $.identifier),
      field('parameters', $.parameter_list),
      $._function_body,
    ),

    enum_declaration: $ => seq(
      optional($.visibility),
      'enum',
      field('name', $.identifier),
      field('body', $.enum_case_list),
      optional(';'),
    ),

    enum_case_list: $ => seq('{', commaSep($.enum_case), optional(','), '}'),

    enum_case: $ => seq(
      field('name', $.identifier),
      optional(seq('(', commaSep($.enum_case_field), optional(','), ')')),
    ),

    enum_case_field: $ => seq(field('type', $._type), optional(field('name', $.identifier))),

    extern_block: $ => seq(
      'extern',
      'cpp',
      optional(field('namespace', $.string_literal)),
      '{',
      repeat(seq(
        optional(field('specialization', $.string_literal)),
        choice($.function_declaration, $.struct_declaration, $.extern_constant),
      )),
      '}',
      optional(';'),
    ),

    extern_constant: $ => seq(
      optional($.visibility),
      'const',
      field('type', $._type),
      field('name', $.identifier),
      ';',
    ),

    // --- 型 ---------------------------------------------------------------------------------

    _type: $ => choice(
      $._type_name,
      $.generic_type,
      $.optional_type,
      $.pointer_type,
      $.function_type,
      $.tuple_type,
      $.array_type,
      $.auto,
    ),

    auto: _ => 'auto',

    // `int` / `Vec2` / `vec.Vec2`（import したモジュールの名前）
    _type_name: $ => choice(alias($.identifier, $.type_identifier), $.scoped_type_identifier),

    scoped_type_identifier: $ => seq(
      field('module', $.identifier),
      '.',
      field('name', alias($.identifier, $.type_identifier)),
    ),

    generic_type: $ => prec.dynamic(1, seq(
      field('name', $._type_name),
      field('arguments', $.type_arguments),
    )),

    type_arguments: $ => seq('<', commaSep1($._type), '>'),

    optional_type: $ => seq($._type, '?'),

    pointer_type: $ => prec.right(seq('*', optional('const'), $._type)),

    function_type: $ => prec.right(seq(
      optional('extern'),
      'fn',
      '(',
      commaSep($._type),
      ')',
      optional(seq('->', field('return_type', $._type))),
    )),

    tuple_type: $ => seq('(', $._type, ',', commaSep1($._type), ')'),

    array_type: $ => seq(field('element', $._type), '[', field('size', $.integer_literal), ']'),

    // --- 文 ---------------------------------------------------------------------------------

    _statement: $ => choice(
      $.block,
      $.variable_declaration,
      $.expression_statement,
      $.if_statement,
      $.while_statement,
      $.for_statement,
      $.for_in_statement,
      $.return_statement,
      $.break_statement,
      $.continue_statement,
      $.defer_statement,
      $.unsafe_block,
    ),

    block: $ => seq('{', repeat($._statement), '}'),

    _variable_declarator: $ => seq(
      optional('const'),
      field('type', $._type),
      field('name', $.identifier),
      optional(seq('=', field('value', $._expression))),
    ),

    variable_declaration: $ => seq($._variable_declarator, ';'),

    expression_statement: $ => choice(
      seq($._expression, ';'),
      // 文として書いた match は `;` を省略できる
      prec(1, $.match_expression),
    ),

    if_statement: $ => prec.right(seq(
      'if',
      '(',
      field('condition', choice($._expression, $.binding)),
      ')',
      field('consequence', $._statement),
      optional(seq('else', field('alternative', $._statement))),
    )),

    // `if (T x = opt)`
    binding: $ => seq(
      field('type', $._type),
      field('name', $.identifier),
      '=',
      field('value', $._expression),
    ),

    while_statement: $ => seq(
      'while',
      '(',
      field('condition', $._expression),
      ')',
      field('body', $._statement),
    ),

    for_statement: $ => seq(
      'for',
      '(',
      field('initializer', optional(choice(
        alias($._variable_declarator, $.variable_declaration),
        $._expression,
      ))),
      ';',
      field('condition', optional($._expression)),
      ';',
      field('update', optional($._expression)),
      ')',
      field('body', $._statement),
    ),

    for_in_statement: $ => seq(
      'for',
      '(',
      field('type', $._type),
      choice(
        field('name', $.identifier),
        seq('(', field('name', $.identifier), ',', field('value', $.identifier), ')'),
      ),
      'in',
      field('iterable', $._expression),
      optional(seq('..', field('end', $._expression))),
      ')',
      field('body', $._statement),
    ),

    return_statement: $ => seq('return', optional($._expression), ';'),

    break_statement: _ => seq('break', ';'),

    continue_statement: _ => seq('continue', ';'),

    defer_statement: $ => seq('defer', $._statement),

    unsafe_block: $ => seq('unsafe', $.block),

    // --- 式 ---------------------------------------------------------------------------------

    _expression: $ => choice(
      $._primary_expression,
      $.unary_expression,
      $.scoped_async_expression,
      $.await_expression,
      $.binary_expression,
      $.assignment_expression,
      $.call_expression,
      $.index_expression,
      $.member_expression,
      $.try_expression,
      $.update_expression,
      $.lambda_expression,
      $.match_expression,
    ),

    _primary_expression: $ => choice(
      $.identifier,
      $.generic_name,
      $.integer_literal,
      $.float_literal,
      $.string_literal,
      $.raw_string_literal,
      $.char_literal,
      $.boolean_literal,
      $.null,
      $.this,
      $.super,
      $.parenthesized_expression,
      $.tuple_expression,
      $.list_literal,
      $.map_literal,
      $.struct_literal,
    ),

    this: _ => 'this',
    super: _ => 'super',
    null: _ => 'null',
    boolean_literal: _ => choice('true', 'false'),

    // `max<int>` / `Stack<int>`
    generic_name: $ => prec.dynamic(1, seq(
      field('name', $.identifier),
      field('arguments', $.type_arguments),
    )),

    parenthesized_expression: $ => seq('(', $._expression, ')'),

    tuple_expression: $ => seq('(', $._expression, ',', commaSep($._expression), optional(','), ')'),

    list_literal: $ => seq('[', commaSep($._expression), optional(','), ']'),

    map_literal: $ => seq('[', commaSep1($.map_entry), optional(','), ']'),

    map_entry: $ => seq(field('key', $._expression), ':', field('value', $._expression)),

    struct_literal: $ => prec(1, seq(
      field('type', choice($.identifier, $.generic_name, $.scoped_type_identifier)),
      '{',
      commaSep($.field_initializer),
      optional(','),
      '}',
    )),

    field_initializer: $ => seq(
      optional(seq(field('name', $.identifier), ':')),
      field('value', $._expression),
    ),

    scoped_async_expression: $ => seq('async', field('scope', $.identifier), field('body', $.block)),
    await_expression: $ => prec(PREC.unary, seq('await', field('task', $._expression))),

    unary_expression: $ => prec(PREC.unary, seq(
      field('operator', choice('-', '!', '~', '++', '--', '&', '*')),
      field('operand', $._expression),
    )),

    update_expression: $ => prec.left(PREC.postfix, seq(
      field('operand', $._expression),
      field('operator', choice('++', '--')),
    )),

    binary_expression: $ => {
      const table = [
        [PREC.coalesce, '??', prec.right],
        [PREC.logical_or, '||', prec.left],
        [PREC.logical_and, '&&', prec.left],
        [PREC.bit_or, '|', prec.left],
        [PREC.bit_xor, '^', prec.left],
        [PREC.bit_and, '&', prec.left],
        [PREC.equality, choice('==', '!='), prec.left],
        [PREC.relational, choice('<', '<=', '>', '>='), prec.left],
        [PREC.shift, choice('<<', '>>'), prec.left],
        [PREC.additive, choice('+', '-'), prec.left],
        [PREC.multiplicative, choice('*', '/', '%'), prec.left],
      ];
      return choice(...table.map(([precedence, operator, assoc]) =>
        // @ts-ignore
        assoc(precedence, seq(
          field('left', $._expression),
          // @ts-ignore
          field('operator', operator),
          field('right', $._expression),
        )),
      ));
    },

    assignment_expression: $ => prec.right(PREC.assign, seq(
      field('left', $._expression),
      field('operator', choice('=', '+=', '-=', '*=', '/=', '%=', '<<=', '>>=', '&=', '|=', '^=')),
      field('right', $._expression),
    )),

    call_expression: $ => prec(PREC.postfix, seq(
      field('function', $._expression),
      field('arguments', $.argument_list),
    )),

    argument_list: $ => seq('(', commaSep($.argument), optional(','), ')'),

    argument: $ => seq(
      optional(seq(field('name', $.identifier), ':')),
      optional('ref'),
      field('value', $._expression),
    ),

    index_expression: $ => prec(PREC.postfix, seq(
      field('object', $._expression),
      '[',
      field('index', $._expression),
      ']',
    )),

    member_expression: $ => prec(PREC.postfix, seq(
      field('object', $._expression),
      choice('.', '?.'),
      field('member', choice($.identifier, alias($.integer_literal, $.tuple_index))),
    )),

    try_expression: $ => prec(PREC.postfix, seq($._expression, '?')),

    lambda_expression: $ => prec.right(seq(
      optional(field('captures', $.capture_list)),
      field('parameters', $.lambda_parameters),
      choice(
        seq('=>', field('body', choice($._expression, $.block))),
        field('body', $.block),
      ),
    )),

    capture_list: $ => seq('[', commaSep1(seq('ref', $.identifier)), ']'),

    lambda_parameters: $ => seq('(', commaSep($.lambda_parameter), optional(','), ')'),

    lambda_parameter: $ => seq(optional(field('type', $._type)), field('name', $.identifier)),

    match_expression: $ => seq(
      'match',
      '(',
      field('value', $._expression),
      ')',
      field('body', $.match_body),
    ),

    // 腕の後ろの `,`（式の腕では要るが、最後の腕とブロックの腕では省略できる。ここでは
    // どれも省略できるとして読む）
    match_body: $ => seq('{', repeat(seq($.match_arm, optional(','))), '}'),

    match_arm: $ => seq(
      field('pattern', $._pattern),
      '=>',
      field('value', choice($._expression, $.block)),
    ),

    // --- パターン -----------------------------------------------------------------------------

    _pattern: $ => choice(
      $.wildcard_pattern,
      $.name_pattern,
      $.case_pattern,
      $.literal_pattern,
    ),

    wildcard_pattern: _ => '_',

    name_pattern: $ => $.identifier,

    case_pattern: $ => seq(
      optional(seq(field('enum', $.identifier), '.')),
      field('name', $.identifier),
      optional(seq('(', commaSep($._pattern), optional(','), ')')),
    ),

    literal_pattern: $ => choice(
      $.integer_literal,
      $.float_literal,
      seq('-', choice($.integer_literal, $.float_literal)),
      $.string_literal,
      $.raw_string_literal,
      $.char_literal,
      $.boolean_literal,
      $.null,
    ),

    // --- リテラル -----------------------------------------------------------------------------

    integer_literal: _ => token(seq(
      choice(
        /0[xX][0-9a-fA-F_]+/,
        /0[bB][01_]+/,
        /[0-9][0-9_]*/,
      ),
      optional(NUMERIC_SUFFIX),
    )),

    float_literal: _ => token(seq(
      choice(
        /[0-9][0-9_]*\.[0-9][0-9_]*([eE][+-]?[0-9_]+)?/,
        /[0-9][0-9_]*[eE][+-]?[0-9_]+/,
      ),
      optional(NUMERIC_SUFFIX),
    )),

    char_literal: _ => token(seq(
      '\'',
      choice(/[^'\\\n]/, /\\u\{[0-9a-fA-F]+\}/, /\\./),
      '\'',
    )),

    string_literal: $ => choice(
      seq(
        '"',
        repeat(choice(
          alias(token.immediate(prec(1, /[^"\\{}\n]+/)), $.string_content),
          $.escape_sequence,
          $.interpolation,
        )),
        token.immediate('"'),
      ),
      seq(
        '"""',
        repeat(choice(
          alias(token.immediate(prec(1, /[^"\\{}]+/)), $.string_content),
          alias(token.immediate(/""?/), $.string_content),
          $.escape_sequence,
          $.interpolation,
        )),
        token.immediate('"""'),
      ),
    ),

    // raw 文字列はエスケープも補間もない
    raw_string_literal: _ => token(choice(
      seq('r"""', repeat(choice(/[^"]/, /"[^"]/, /""[^"]/)), '"""'),
      seq('r"', /[^"\n]*/, '"'),
    )),

    escape_sequence: _ => token.immediate(choice(
      /\\u\{[0-9a-fA-F]+\}/,
      /\\[^\n]/,
    )),

    interpolation: $ => seq(
      token.immediate('{'),
      field('value', $._expression),
      optional(field('format', $.format_spec)),
      '}',
    ),

    format_spec: _ => token(seq(':', /[^}"\n{]*/)),

    // --- コメントと名前 -------------------------------------------------------------------------

    line_comment: _ => token(seq('//', /[^\n]*/)),

    identifier: _ => /[A-Za-z_][A-Za-z0-9_]*/,
  },
});

/**
 * rule を sep で区切った 1 個以上の並び。
 * @param {RuleOrLiteral} rule
 * @param {RuleOrLiteral} sep
 */
function sep1(rule, sep) {
  return seq(rule, repeat(seq(sep, rule)));
}

/**
 * rule を `,` で区切った 1 個以上の並び。
 * @param {RuleOrLiteral} rule
 */
function commaSep1(rule) {
  return sep1(rule, ',');
}

/**
 * rule を `,` で区切った 0 個以上の並び。
 * @param {RuleOrLiteral} rule
 */
function commaSep(rule) {
  return optional(commaSep1(rule));
}
