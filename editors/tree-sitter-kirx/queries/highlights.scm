; kirx の色付け（キャプチャの名前は nvim-treesitter の決まりに合わせる）
;
; 同じ所に当たるパターンは、後に書いたものが優先される。一般的な規則を先に、特別な規則を後に書く。

; --- 名前 ---------------------------------------------------------------------

(identifier) @variable

((identifier) @constant
  (#match? @constant "^[A-Z][A-Z0-9_]+$"))

(type_identifier) @type

((type_identifier) @type.builtin
  (#any-of? @type.builtin
    "void" "bool" "char" "string" "int" "uint" "float" "double"
    "i8" "i16" "i32" "i64" "isize" "u8" "u16" "u32" "u64" "usize" "f32" "f64"
    "List" "Slice" "Span" "Map" "Set" "Result" "Mutex" "Atomic" "Channel"))

(auto) @type.builtin

(scoped_type_identifier
  module: (identifier) @module)

(module_path (identifier) @module)

(import_declaration
  alias: (identifier) @module)

(import_list (identifier) @variable)

(type_parameter
  name: (identifier) @type)

(struct_declaration
  name: (identifier) @type.definition)

(enum_declaration
  name: (identifier) @type.definition)

(enum_case
  name: (identifier) @constant)

(case_pattern
  enum: (identifier) @type)

(case_pattern
  name: (identifier) @constant)

(struct_literal
  type: (identifier) @type)

(generic_name
  name: (identifier) @type)

; 引数とフィールド
(parameter
  name: (identifier) @variable.parameter)

(field_parameter
  name: (identifier) @variable.parameter)

(lambda_parameter
  name: (identifier) @variable.parameter)

(argument
  name: (identifier) @variable.parameter)

(field_declaration
  name: (identifier) @property)

(field_initializer
  name: (identifier) @property)

(member_expression
  member: (identifier) @property)

(implicit_member_expression
  member: (identifier) @property)

(impl_declaration
  group: (identifier) @property)

(tuple_index) @property

(enum_case_field
  name: (identifier) @variable.member)

; 関数とメソッド
(function_declaration
  name: (identifier) @function)

(method_declaration
  name: (identifier) @function.method)

(operator_name) @function.method

(constructor_declaration
  name: (identifier) @constructor)

(destructor_declaration
  name: (identifier) @constructor)

(call_expression
  function: (identifier) @function.call)

(call_expression
  function: (generic_name
    name: (identifier) @function.call))

(call_expression
  function: (member_expression
    member: (identifier) @function.method.call))

(call_expression
  function: (implicit_member_expression
    member: (identifier) @function.method.call))

((call_expression
  function: (identifier) @function.builtin)
  (#any-of? @function.builtin "println" "print"))

; --- リテラル ---------------------------------------------------------------------

(integer_literal) @number

(float_literal) @number.float

(boolean_literal) @boolean

(null) @constant.builtin

[
  (this)
  (super)
] @variable.builtin

(string_literal) @string

(raw_string_literal) @string

(string_content) @string

(char_literal) @character

(escape_sequence) @string.escape

(format_spec) @string.special

(interpolation
  "{" @punctuation.special
  "}" @punctuation.special)

(wildcard_pattern) @variable.builtin

; --- コメント ---------------------------------------------------------------------

(line_comment) @comment

(block_comment) @comment

((line_comment) @comment.documentation
  (#match? @comment.documentation "^///[^/]"))

; --- キーワード -------------------------------------------------------------------

[
  "struct"
  "class"
  "interface"
  "enum"
  "impl"
] @keyword.type

[
  "pub"
  "public"
  "private"
  "protected"
  "static"
  "const"
  "virtual"
  "override"
  "unique"
  "shared"
  "weak"
  "unsafe"
  "noalloc"
  "extern"
  "ref"
  "escaping"
] @keyword.modifier

(visibility) @keyword.modifier

["fn" "init" "drop"] @keyword.function
["async" "await" "as"] @keyword

"operator" @keyword.operator

[
  "if"
  "else"
  "match"
] @keyword.conditional

[
  "while"
  "for"
  "in"
  "break"
  "continue"
] @keyword.repeat

"return" @keyword.return

"defer" @keyword

[
  "import"
  "part"
  "cpp"
] @keyword.import

; --- 記号 -------------------------------------------------------------------------

[
  "="
  "+="
  "-="
  "*="
  "/="
  "%="
  "<<="
  ">>="
  "&="
  "|="
  "^="
  "=="
  "!="
  "<"
  "<="
  ">"
  ">="
  "+"
  "-"
  "*"
  "/"
  "%"
  "<<"
  ">>"
  "&"
  "|"
  "^"
  "~"
  "!"
  "&&"
  "||"
  "??"
  "++"
  "--"
  "?"
  "?."
  ".."
  "=>"
  "->"
] @operator

[
  "("
  ")"
  "["
  "]"
  "{"
  "}"
] @punctuation.bracket

[
  ";"
  ","
  "."
  ":"
  "::"
] @punctuation.delimiter
