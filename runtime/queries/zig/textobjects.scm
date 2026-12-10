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
