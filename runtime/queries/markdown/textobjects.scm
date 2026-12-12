; Text objects for Markdown (the block grammar), written for celix from its
; node types. Capture names are those of the C query. A section, a heading
; and what follows it up to the next heading of its level or above, is the
; class object, inside being what follows the heading; a fenced code block
; is the function object, inside being its code; the entries are the items
; of a list. Inline text is another grammar's. Markdown has no parameter,
; test or comment of its own.

(section
  (atx_heading)
  .
  ((_)+ @class.inside)?) @class.around

(fenced_code_block
  (code_fence_content)? @function.inside) @function.around

(list_item) @entry.inside @entry.around
