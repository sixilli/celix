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

; An entry: an element of an array or tuple, a field of a struct literal or
; declaration, a variant, a parameter, an argument. Around takes the comma
; after it.
(array_expression
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(tuple_expression
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(field_initializer_list
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(field_declaration_list
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(enum_variant_list
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(parameters
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(arguments
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))
