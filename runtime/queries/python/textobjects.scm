; Text objects for Python, written for celix from the grammar's node types.
; Capture names are those of the C query: <object>.around is the whole,
; <object>.inside what it holds; around a parameter takes the comma after it.

(function_definition
  body: (block) @function.inside) @function.around

(lambda
  body: (_) @function.inside) @function.around

(class_definition
  body: (block) @class.inside) @class.around

(parameters
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(lambda_parameters
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(argument_list
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(comment) @comment.inside

(comment)+ @comment.around

; An entry: an element of a list, tuple or set, a pair of a dictionary, a
; parameter, an argument. Around takes the comma after it.
(list
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(tuple
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(set
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(dictionary
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(parameters
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(argument_list
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))
