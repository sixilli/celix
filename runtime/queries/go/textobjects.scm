; Text objects for Go, written for celix from the grammar's node types.
; Capture names are those of the C query: <object>.around is the whole,
; <object>.inside what it holds; around a parameter takes the comma after it.

(function_declaration
  body: (block) @function.inside) @function.around

(method_declaration
  body: (block) @function.inside) @function.around

(func_literal
  body: (block) @function.inside) @function.around

(type_declaration
  (type_spec
    type: (struct_type
            (field_declaration_list) @class.inside))) @class.around

(type_declaration
  (type_spec
    type: (interface_type) @class.inside)) @class.around

(parameter_list
  ([(parameter_declaration) (variadic_parameter_declaration)] @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(argument_list
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(comment) @comment.inside

(comment)+ @comment.around

; An entry: an element, or a key and its value, of a composite literal; a
; parameter; an argument. Around takes the comma after it.
(literal_value
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(parameter_list
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(argument_list
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))
