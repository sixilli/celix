; Text objects for Lua, written for celix from the grammar's node types.
; Capture names are those of the C query: <object>.around is the whole,
; <object>.inside what it holds; around a parameter takes the comma after it.
; Lua has no class syntax, so there is no class object.

(function_declaration
  body: (block)? @function.inside) @function.around

(function_definition
  body: (block)? @function.inside) @function.around

(parameters
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(arguments
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(comment) @comment.inside

(comment)+ @comment.around

; An entry: a field of a table constructor, a parameter, an argument.
; Around takes the separator after it.
(table_constructor
  ((field) @entry.inside @entry.around
   .
   [","  ";"]? @entry.around))

(parameters
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(arguments
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))
