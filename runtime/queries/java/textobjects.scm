; Text objects for Java, written for celix from the grammar's node types.
; Capture names are those of the C query: <object>.around is the whole,
; <object>.inside what it holds; around a parameter takes the comma after it.

(method_declaration
  body: (block) @function.inside) @function.around

(constructor_declaration
  body: (constructor_body) @function.inside) @function.around

(lambda_expression
  body: (_) @function.inside) @function.around

(class_declaration
  body: (class_body) @class.inside) @class.around

(record_declaration
  body: (class_body) @class.inside) @class.around

(interface_declaration
  body: (interface_body) @class.inside) @class.around

(enum_declaration
  body: (enum_body) @class.inside) @class.around

(annotation_type_declaration
  body: (annotation_type_body) @class.inside) @class.around

(formal_parameters
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(argument_list
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

[(line_comment) (block_comment)] @comment.inside

[(line_comment) (block_comment)]+ @comment.around

; An entry: an element of an array initialiser, an enum constant, a
; parameter, an argument. Around takes the comma after it.
(array_initializer
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(element_value_array_initializer
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(enum_body
  ((enum_constant) @entry.inside @entry.around
   .
   ","? @entry.around))

(formal_parameters
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(argument_list
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))
