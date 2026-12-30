; Text objects for OCaml, written for celix from the grammar's node types.
; Capture names are those of the C query: <object>.around is the whole,
; <object>.inside what it holds.

(value_definition
  ["let" (let_operator)] @function.around
  .
  (let_binding
    (parameter)
    body: (_) @function.inside) @function.around)

(value_definition
  "let" @function.around
  .
  (attribute_id)
  .
  (let_binding
    (parameter)
    body: (_) @function.inside) @function.around)

(value_definition
  ["and" (let_and_operator)] @function.around
  .
  (let_binding
    (parameter)
    body: (_) @function.inside) @function.around)

(value_definition
  ["let" (let_operator)] @function.around
  .
  (let_binding
    body: [(fun_expression body: (_) @function.inside)
           (function_expression) @function.inside]) @function.around)

(value_definition
  "let" @function.around
  .
  (attribute_id)
  .
  (let_binding
    body: [(fun_expression body: (_) @function.inside)
           (function_expression) @function.inside]) @function.around)

(value_definition
  ["and" (let_and_operator)] @function.around
  .
  (let_binding
    body: [(fun_expression body: (_) @function.inside)
           (function_expression) @function.inside]) @function.around)

(fun_expression
  body: (_) @function.inside) @function.around

(function_expression) @function.around

(method_definition
  body: (_)? @function.inside) @function.around

(method_specification) @function.around

(value_specification) @function.around

(external) @function.around

(type_definition
  "type" @class.around
  .
  (type_binding
    body: (_)? @class.inside) @class.around)

(type_definition
  "type" @class.around
  .
  (attribute_id)
  .
  (type_binding
    body: (_)? @class.inside) @class.around)

(type_definition
  "and" @class.around
  .
  (type_binding
    body: (_)? @class.inside) @class.around)

(module_definition
  "module" @class.around
  .
  (module_binding
    body: (_)? @class.inside) @class.around)

(module_definition
  "module" @class.around
  .
  (attribute_id)
  .
  (module_binding
    body: (_)? @class.inside) @class.around)

(module_definition
  "and" @class.around
  .
  (module_binding
    body: (_)? @class.inside) @class.around)

(module_type_definition
  body: (_)? @class.inside) @class.around

(class_definition
  "class" @class.around
  .
  (class_binding
    body: (_)? @class.inside) @class.around)

(class_definition
  "class" @class.around
  .
  (attribute_id)
  .
  (class_binding
    body: (_)? @class.inside) @class.around)

(class_definition
  "and" @class.around
  .
  (class_binding
    body: (_)? @class.inside) @class.around)

(class_type_definition
  "class" @class.around
  .
  (class_type_binding
    body: (_) @class.inside) @class.around)

(class_type_definition
  "class" @class.around
  .
  (attribute_id)
  .
  (class_type_binding
    body: (_) @class.inside) @class.around)

(class_type_definition
  "and" @class.around
  .
  (class_type_binding
    body: (_) @class.inside) @class.around)

(parameter) @parameter.inside @parameter.around

(module_parameter) @parameter.inside @parameter.around

(application_expression
  argument: (_) @parameter.inside @parameter.around)

(comment) @comment.inside

(comment)+ @comment.around

; An entry: an element of a list, array or tuple, a field of a record, a
; variant constructor, a match case, a parameter, an argument. Around takes
; the separator after it where there is one.
(list_expression
  ((_) @entry.inside @entry.around
   .
   ";"? @entry.around))

(array_expression
  ((_) @entry.inside @entry.around
   .
   ";"? @entry.around))

(tuple_expression
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(record_expression
  ((field_expression) @entry.inside @entry.around
   .
   ";"? @entry.around))

(record_declaration
  ((field_declaration) @entry.inside @entry.around
   .
   ";"? @entry.around))

(variant_declaration
  ((constructor_declaration) @entry.inside @entry.around
   .
   "|"? @entry.around))

(match_case) @entry.inside @entry.around

(parameter) @entry.inside @entry.around

(module_parameter) @entry.inside @entry.around

(application_expression
  argument: (_) @entry.inside @entry.around)
