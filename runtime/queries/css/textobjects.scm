; Text objects for CSS, written for celix from the grammar's node types.
; Capture names are those of the C query. CSS has no function or test: a
; function call's arguments are its parameters; a rule set and a block-bodied
; at-rule are the class objects, inside being the braces and what they hold;
; the entries are the declarations of a block, the selectors of a rule and
; the arguments of a call. Around takes the comma after an argument or a
; selector; a declaration carries its own semicolon.

(rule_set
  (block) @class.inside) @class.around

(media_statement
  (block) @class.inside) @class.around

(supports_statement
  (block) @class.inside) @class.around

(at_rule
  (block) @class.inside) @class.around

(keyframes_statement
  (keyframe_block_list) @class.inside) @class.around

(arguments
  ((_) @parameter.inside @parameter.around
   .
   ","? @parameter.around))

(comment) @comment.inside

(comment)+ @comment.around

(block
  (declaration) @entry.inside @entry.around)

(selectors
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(arguments
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))
