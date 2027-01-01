; kirx の色付け（Helix 用）
;
; editors/tree-sitter-kirx/queries/highlights.scm（Neovim 用）のパターンを、Helix のキャプチャの
; 名前に置き換え、順を逆にしたもの。Neovim は後に書いたパターンを、Helix は先に書いたパターンを
; 優先するため。元のファイルを変えたら、こちらも合わせて変える。

[
  ";"
  ","
  "."
  ":"
  "::"
] @punctuation.delimiter

[
  "("
  ")"
  "["
  "]"
  "{"
  "}"
] @punctuation.bracket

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
  "import"
  "part"
  "cpp"
] @keyword.control.import

"defer" @keyword

"return" @keyword.control.return

[
  "while"
  "for"
  "in"
  "break"
  "continue"
] @keyword.control.repeat

[
  "if"
  "else"
  "match"
] @keyword.control.conditional

"operator" @keyword.operator

["async" "await" "as"] @keyword

["fn" "init" "drop"] @keyword.function

(visibility) @keyword.storage.modifier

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
] @keyword.storage.modifier

[
  "struct"
  "class"
  "interface"
  "enum"
  "impl"
] @keyword.storage.type

((line_comment) @comment.block.documentation
  (#match? @comment.block.documentation "^///[^/]"))

(block_comment) @comment

(line_comment) @comment

(wildcard_pattern) @variable.builtin

(interpolation
  "{" @punctuation.special
  "}" @punctuation.special)

(format_spec) @string.special

(escape_sequence) @constant.character.escape

(char_literal) @constant.character

(string_content) @string

(raw_string_literal) @string

(string_literal) @string

[
  (this)
  (super)
] @variable.builtin

(null) @constant.builtin

(boolean_literal) @constant.builtin.boolean

(float_literal) @constant.numeric.float

(integer_literal) @constant.numeric.integer

((call_expression
  function: (identifier) @function.builtin)
  (#any-of? @function.builtin "println" "print"))

(call_expression
  function: (implicit_member_expression
    member: (identifier) @function.method))

(call_expression
  function: (member_expression
    member: (identifier) @function.method))

(call_expression
  function: (generic_name
    name: (identifier) @function))

(call_expression
  function: (identifier) @function)

(destructor_declaration
  name: (identifier) @constructor)

(constructor_declaration
  name: (identifier) @constructor)

(operator_name) @function.method

(method_declaration
  name: (identifier) @function.method)

(function_declaration
  name: (identifier) @function)

(enum_case_field
  name: (identifier) @variable.other.member)

(tuple_index) @variable.other.member

(impl_declaration
  group: (identifier) @variable.other.member)

(implicit_member_expression
  member: (identifier) @variable.other.member)

(member_expression
  member: (identifier) @variable.other.member)

(field_initializer
  name: (identifier) @variable.other.member)

(field_declaration
  name: (identifier) @variable.other.member)

(argument
  name: (identifier) @variable.parameter)

(lambda_parameter
  name: (identifier) @variable.parameter)

(field_parameter
  name: (identifier) @variable.parameter)

(parameter
  name: (identifier) @variable.parameter)

(generic_name
  name: (identifier) @type)

(struct_literal
  type: (identifier) @type)

(case_pattern
  name: (identifier) @constant)

(case_pattern
  enum: (identifier) @type)

(enum_case
  name: (identifier) @constant)

(enum_declaration
  name: (identifier) @type)

(struct_declaration
  name: (identifier) @type)

(type_parameter
  name: (identifier) @type)

(import_list (identifier) @variable)

(import_declaration
  alias: (identifier) @namespace)

(module_path (identifier) @namespace)

(scoped_type_identifier
  module: (identifier) @namespace)

(auto) @type.builtin

((type_identifier) @type.builtin
  (#any-of? @type.builtin
    "void" "bool" "char" "string" "int" "uint" "float" "double"
    "i8" "i16" "i32" "i64" "isize" "u8" "u16" "u32" "u64" "usize" "f32" "f64"
    "List" "Slice" "Span" "Map" "Set" "Result" "Mutex" "Atomic" "Channel"))

(type_identifier) @type

((identifier) @constant
  (#match? @constant "^[A-Z][A-Z0-9_]+$"))

(identifier) @variable
