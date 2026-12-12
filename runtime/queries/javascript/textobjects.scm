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

; An entry: an element of an array, a property of an object (a pair, a
; shorthand, a spread, a method), a name imported, a parameter, an argument.
; Around takes the comma after it.
(array
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(array_pattern
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(object
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(object_pattern
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(named_imports
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(formal_parameters
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(arguments
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

; A markup element: a JSX element with its tags (around), or what is between
; them (inside). The JSX nodes belong to the JavaScript and TSX grammars, not
; to the TypeScript grammar, which inherits this file: the patterns it lacks
; the nodes for are left out of its query without a note.
(jsx_element
  (jsx_opening_element)
  .
  ((_)+ @markup.inside)?
  .
  (jsx_closing_element)) @markup.around

(jsx_self_closing_element) @markup.around
