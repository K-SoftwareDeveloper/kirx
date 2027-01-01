; 名前の有効範囲（同じ変数の出現をまとめてハイライトする）

[
  (function_declaration)
  (method_declaration)
  (constructor_declaration)
  (destructor_declaration)
  (init_declaration)
  (drop_declaration)
  (lambda_expression)
  (block)
  (for_statement)
  (for_in_statement)
  (match_arm)
] @local.scope

(parameter
  name: (identifier) @local.definition)

(field_parameter
  name: (identifier) @local.definition)

(lambda_parameter
  name: (identifier) @local.definition)

(variable_declaration
  name: (identifier) @local.definition)

(binding
  name: (identifier) @local.definition)

(for_in_statement
  name: (identifier) @local.definition)

(for_in_statement
  value: (identifier) @local.definition)

(name_pattern
  (identifier) @local.definition)

(identifier) @local.reference
