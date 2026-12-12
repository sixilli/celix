; Text objects for Bash, written for celix from the grammar's node types.
; Capture names are those of the C query: <object>.around is the whole,
; <object>.inside what it holds. Shell has no classes and no declared
; parameters, so there is no class object; a command's arguments are its
; parameters, and the elements of an array and the branches of a case are
; its entries.

(function_definition
  body: (_) @function.inside) @function.around

(command
  argument: (_) @parameter.inside @parameter.around)

(comment) @comment.inside

(comment)+ @comment.around

(array
  (_) @entry.inside @entry.around)

(case_item) @entry.inside @entry.around
