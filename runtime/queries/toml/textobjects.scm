; Text objects for TOML, written for celix from the grammar's node types.
; Capture names are those of the C query. A table, or an array of tables'
; element, is the class object: around is the header and its keys, inside the
; keys. The entries are the key/value pairs of the file, a table or an
; inline table, and the elements of an array; around takes the comma after
; an element of an array or an inline table. TOML has no function, parameter
; or test.

(table
  (pair)+ @class.inside) @class.around

(table_array_element
  (pair)+ @class.inside) @class.around

(comment) @comment.inside

(comment)+ @comment.around

(document
  (pair) @entry.inside @entry.around)

(table
  (pair) @entry.inside @entry.around)

(table_array_element
  (pair) @entry.inside @entry.around)

(inline_table
  ((pair) @entry.inside @entry.around
   .
   ","? @entry.around))

(array
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))
