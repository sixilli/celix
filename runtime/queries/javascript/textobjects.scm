; Text objects for JavaScript, written for celix from the grammar's node
; types. Capture names are those of the C query: <object>.around is the whole,
; <object>.inside what it holds; around a parameter takes the comma after it.
; TypeScript and TSX add to these (`inherits`).

(function_declaration
  body: (statement_block) @function.inside) @function.around

(generator_function_declaration
  body: (statement_block) @function.inside) @function.around

(function_expression
  body: (statement_block) @function.inside) @function.around

(generator_function
  body: (statement_block) @function.inside) @function.around

(method_definition
  body: (statement_block) @function.inside) @function.around

(arrow_function
  body: (_) @function.inside) @function.around

(class_declaration
  body: (class_body) @class.inside) @class.around

(class
  body: (class_body) @class.inside) @class.around

(formal_parameters
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(arguments
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(comment) @comment.inside

(comment)+ @comment.around
