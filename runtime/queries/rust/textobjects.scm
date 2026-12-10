; Text objects for Rust, written for celix from the grammar's node types.
; Capture names are those of the C query: <object>.around is the whole,
; <object>.inside what it holds; around a parameter takes the comma after it.

(function_item
  body: (block) @function.inside) @function.around

(closure_expression
  body: (_) @function.inside) @function.around

(struct_item
  body: (_) @class.inside) @class.around

(union_item
  body: (field_declaration_list) @class.inside) @class.around

(enum_item
  body: (enum_variant_list) @class.inside) @class.around

(trait_item
  body: (declaration_list) @class.inside) @class.around

(impl_item
  body: (declaration_list) @class.inside) @class.around

(parameters
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(closure_parameters
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(arguments
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

[(line_comment) (block_comment)] @comment.inside

[(line_comment) (block_comment)]+ @comment.around
