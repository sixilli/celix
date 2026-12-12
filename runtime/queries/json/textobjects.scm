; Text objects for JSON, written for celix from the grammar's node types.
; Capture names are those of the C query. A JSON file has no function, class,
; parameter or test, so only entries and comments are here: an entry is a
; member of an object (key and value together) or an element of an array,
; and around takes the comma after it.

(object
  ((pair) @entry.inside @entry.around
   .
   ","? @entry.around))

(array
  ((_) @entry.inside @entry.around
   .
   ","? @entry.around))

(comment) @comment.inside

(comment)+ @comment.around
