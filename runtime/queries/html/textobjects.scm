; Text objects for HTML, written for celix from the grammar's node types.
; Capture names are those of the C query. Only the markup element is here:
; markup.around is the element with its tags, markup.inside what is between
; them. An element with no end tag (<br>) has an around only.

(element
  (start_tag)
  .
  ((_)+ @markup.inside)?
  .
  (end_tag)) @markup.around

(element
  (start_tag) .) @markup.around

[(script_element) (style_element)] @markup.around
