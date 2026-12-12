; Text objects for C: the stretches of a file that "a function", "a type",
; "a parameter" and "a comment" mean, for selecting (m a, m i) and for
; moving between (] and [).
;
; Written for celix. The capture names are the convention editors share:
; <object>.around is the whole thing, <object>.inside what it holds. Where
; several nodes of one match carry the same name, the object runs from
; the first to the last of them.

; A function: all of its definition; inside, its body.
(function_definition
  body: (compound_statement) @function.inside) @function.around

; A type with a body: struct, union, enum. Inside, the body.
(struct_specifier
  body: (field_declaration_list) @class.inside) @class.around

(union_specifier
  body: (field_declaration_list) @class.inside) @class.around

(enum_specifier
  body: (enumerator_list) @class.inside) @class.around

; A parameter of a declaration, or an argument of a call. Around takes the
; comma after it as well, so that deleting one leaves a list that still
; reads right (except for the last, which has no comma after it).
(parameter_list
  ((parameter_declaration) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(argument_list
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

; A comment; around, a run of comments one after another.
(comment) @comment.inside

(comment)+ @comment.around

; An entry: an element of an initialiser list or an enum, a parameter, an
; argument. Around takes the comma after it, as for a parameter.
(initializer_list
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(enumerator_list
  ((enumerator) @entry.inside @entry.around
   .
   ","? @entry.around))

(parameter_list
  ((parameter_declaration) @entry.inside @entry.around
   .
   ","? @entry.around))

(argument_list
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))
