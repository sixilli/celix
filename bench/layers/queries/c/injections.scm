; For bench/micro.c: C in the string given to a call of c(), so that a C
; file has layers without any other grammar installed.
((call_expression
  function: (identifier) @_f
  arguments: (argument_list (string_literal (string_content) @injection.content)))
  (#eq? @_f "c")
  (#set! injection.language "c"))
