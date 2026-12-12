; Text objects for TypeScript: what it has beyond JavaScript, whose query it
; is added to. Written for celix from the grammar's node types, with the
; capture names of the C query.
; inherits: javascript

(abstract_class_declaration
  body: (class_body) @class.inside) @class.around

(interface_declaration
  body: (interface_body) @class.inside) @class.around

(enum_declaration
  body: (enum_body) @class.inside) @class.around

(function_signature) @function.around

(method_signature) @function.around

(abstract_method_signature) @function.around

; An entry: a member of an object type or an enum, an element of a tuple
; type. Around takes the comma or semicolon after it.
(object_type
  ((_) @entry.inside @entry.around
   .
   [","  ";"]? @entry.around))

(enum_body
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(tuple_type
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))
