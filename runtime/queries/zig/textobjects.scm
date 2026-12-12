; Text objects for Zig, written for celix from the grammar's node types.
; Capture names are those of the C query: <object>.around is the whole,
; <object>.inside what it holds; around a parameter takes the comma after it.
; Zig's types are expressions with no body node of their own, so a type has
; an around and no inside.

(function_declaration
  body: (block) @function.inside) @function.around

[(struct_declaration) (enum_declaration) (union_declaration) (opaque_declaration)] @class.around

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

; An entry: an element or a field of an initialiser list, a field of a
; container, a parameter, an argument. Around takes the comma after it.
(initializer_list
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

((container_field) @entry.inside @entry.around
 .
 ","? @entry.around)

(parameters
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(arguments
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(call_expression
  "("
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))
