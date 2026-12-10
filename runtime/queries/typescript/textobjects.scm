; Text objects for TypeScript: what it has beyond JavaScript, whose query it
; is added to (`inherits` in languages.toml). Written for celix from the
; grammar's node types, with the capture names of the C query.

(abstract_class_declaration
  body: (class_body) @class.inside) @class.around

(interface_declaration
  body: (interface_body) @class.inside) @class.around

(enum_declaration
  body: (enum_body) @class.inside) @class.around

(function_signature) @function.around

(method_signature) @function.around

(abstract_method_signature) @function.around
