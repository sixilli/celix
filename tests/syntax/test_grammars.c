// Which of the grammars in the runtime directories work: each is loaded, its
// highlight query is looked over, and a short sample is parsed and coloured.
// What is wrong with the queries is printed, not failed on: it is a list to
// work through. A grammar that does not load, or a sample that lacks the
// colours it should have, fails.
//
// The grammars are the person's to have or not, so nothing here runs unless
// CELIX_TEST_GRAMMARS=1 is set. CELIX_TEST_GRAMMAR_DIR names one more
// runtime directory to look in (build/grammar-try, say).
#include <tree_sitter/api.h>

#include "core/str.h"
#include "core/text.h"
#include "editor/languages_file.h"
#include "platform/os.h"
#include "syntax/locals.h"
#include "syntax/scope.h"
#include "syntax/syntax.h"

#include "test.h"

typedef struct GrammarSample {
    const char *name;
    Scope want[3]; // each must colour some byte of the sample; SCOPE_NONE: not asked
    const char *text;
    // Text objects: NULL where the language has no query. The function that
    // holds `fn_anchor` must start with `fn_head`; the parameter that holds
    // the first byte of `param` must be exactly `param`.
    const char *fn_anchor;
    const char *fn_head;
    const char *param;
} GrammarSample;

static const GrammarSample SAMPLES[] = {
    {"bash",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "#!/bin/bash\n# greet\nname=\"world\"\nif [ -n \"$name\" ]; then\n"
     "  echo \"hello $name\"\nfi\nfor i in 1 2 3; do\n  echo $i\ndone\n"
     "greet() { return 0; }\n",
     "return 0", "greet()", "\"hello $name\""},
    {"c",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "#include <stdio.h>\n\n/* entry */\nint main(void) {\n    // say hello\n"
     "    const char *s = \"hello\";\n    for (int i = 0; i < 3; i++) {\n"
     "        printf(\"%s\\n\", s);\n    }\n    return 0;\n}\n",
     "printf", "int main", "void"},
    {"cpp",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "#include <string>\n\n// a class\nclass Greeter {\npublic:\n"
     "    std::string name = \"world\";\n    virtual ~Greeter() = default;\n"
     "    auto greet() const -> std::string { return \"hi \" + name; }\n};\n"
     "namespace app { template <typename T> T id(T v) { return v; } }\n",
     "return v", "T id", "T v"},
    {"css",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "@import \"base.css\";\n/* page */\nbody {\n  color: #333;\n  margin: 0 auto;\n"
     "  font-family: \"Helvetica\", sans-serif;\n}\na:hover { color: red; }\n"
     ".card > p { padding: 4px; }\n@media (max-width: 600px) { body { margin: 0; } }\n",
     NULL, NULL, NULL},
    {"go",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "package main\n\nimport \"fmt\"\n\n// greet says hello\nfunc greet(name string) string {\n"
     "\treturn \"hello \" + name\n}\n\nfunc main() {\n\tfor i := 0; i < 3; i++ {\n"
     "\t\tfmt.Println(greet(\"world\"))\n\t}\n}\n",
     "return \"hello", "func greet", "name string"},
    {"html",
     {SCOPE_TAG, SCOPE_STRING, SCOPE_COMMENT},
     "<!DOCTYPE html>\n<html>\n<head><title>Hi</title></head>\n<!-- body follows -->\n"
     "<body class=\"main\">\n  <p id=\"a\">hello</p>\n  <a href=\"/x\">link</a>\n</body>\n"
     "</html>\n",
     NULL, NULL, NULL},
    {"java",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "package app;\n\n/** A greeter. */\npublic class Greeter {\n    // the name\n"
     "    private final String name = \"world\";\n    public String greet(String who) {\n"
     "        return \"hello \" + who;\n    }\n}\n",
     "return \"hello", "public String greet", "String who"},
    {"javascript",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "// greet\nconst name = \"world\";\nfunction greet(who) {\n  return `hello ${who}`;\n}\n"
     "class A { constructor() { this.x = 1; } }\nfor (let i = 0; i < 3; i++) {\n"
     "  console.log(greet(name));\n}\nexport default greet;\n",
     "return `hello", "function greet", "who"},
    {"json",
     {SCOPE_NONE, SCOPE_STRING, SCOPE_NONE},
     "{\n  \"name\": \"celix\",\n  \"version\": 1,\n  \"tags\": [\"a\", \"b\"],\n"
     "  \"nested\": {\"ok\": true, \"none\": null},\n  \"pi\": 3.14,\n  \"empty\": {},\n"
     "  \"list\": [1, 2, 3],\n  \"last\": \"x\"\n}\n",
     NULL, NULL, NULL},
    {"lua",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "-- greet\nlocal name = \"world\"\nlocal function greet(who)\n  return \"hello \" .. who\nend\n"
     "for i = 1, 3 do\n  print(greet(name))\nend\nif name then print('yes') end\n"
     "return { greet = greet }\n",
     "return \"hello", "local function greet", "who"},
    {"markdown",
     {SCOPE_PUNCTUATION, SCOPE_LABEL, SCOPE_NONE},
     "# Title\n\nSome text with a star.\n\n- one\n- two\n\n> quoted\n\n"
     "```c\nint x;\n```\n\n[ref]: https://example.invalid\n",
     NULL, NULL, NULL},
    {"markdown_inline",
     {SCOPE_STRING_SPECIAL, SCOPE_NONE, SCOPE_NONE},
     "Some *stress*, a `span`, Q&amp;A and a [link](https://example.invalid).\n",
     NULL, NULL, NULL},
    {"ocaml",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "(* greet *)\nlet greet who =\n  \"hello \" ^ who\n\n"
     "let () =\n  for i = 1 to 3 do\n    print_endline (greet \"world\")\n  done\n",
     "\"hello \"", "let greet", "who"},
    {"ocaml_interface",
     {SCOPE_KEYWORD, SCOPE_TYPE, SCOPE_COMMENT},
     "(* greeter signature *)\ntype greeter = { name : string }\n\n"
     "val greet : string -> string\n",
     NULL, NULL, NULL},
    {"python",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "# greet\nimport os\n\ndef greet(name):\n    \"\"\"Say hello.\"\"\"\n"
     "    return \"hello \" + name\n\nclass A:\n    x = 1\n\nfor i in range(3):\n"
     "    print(greet('world'))\n",
     "return \"hello", "def greet", "name"},
    {"rust",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "// greet\nuse std::fmt;\n\nstruct Greeter {\n    name: String,\n}\n\nimpl Greeter {\n"
     "    fn greet(&self) -> String {\n        format!(\"hello {}\", self.name)\n    }\n}\n"
     "fn main() { let g = Greeter { name: \"world\".to_string() }; println!(\"{}\", g.greet()); }\n",
     "format!", "fn greet", "&self"},
    {"toml",
     {SCOPE_NONE, SCOPE_STRING, SCOPE_COMMENT},
     "# a file\ntitle = \"celix\"\nversion = 1\nenabled = true\n\n[owner]\nname = \"a\"\n"
     "tags = [\"x\", \"y\"]\n\n[[items]]\nid = 3\n",
     NULL, NULL, NULL},
    {"typescript",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "// greet\ninterface Named { name: string }\nconst name: string = \"world\";\n"
     "function greet(who: Named): string {\n  return `hello ${who.name}`;\n}\n"
     "class A implements Named { name = \"a\"; }\nfor (let i = 0; i < 3; i++) {\n"
     "  console.log(greet(new A()));\n}\nexport default greet;\n",
     "return `hello", "function greet", "who: Named"},
    {"tsx",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_TAG},
     "// greet\nfunction Greet(props: { name: string }) {\n"
     "  return <div className=\"x\">hello {props.name}</div>;\n}\nexport default Greet;\n",
     "return <div", "function Greet", "props: { name: string }"},
    {"zig",
     {SCOPE_KEYWORD, SCOPE_STRING, SCOPE_COMMENT},
     "const std = @import(\"std\");\n\n// greet\nfn greet(name: []const u8) void {\n"
     "    std.debug.print(\"hello {s}\\n\", .{name});\n}\n\npub fn main() void {\n"
     "    var i: u32 = 0;\n    while (i < 3) : (i += 1) greet(\"world\");\n}\n",
     "std.debug.print", "fn greet", "name: []const u8"},
};

typedef enum ObjectMode {
    OBJECT_AROUND, // the object around the byte `at` starts
    OBJECT_INSIDE, // what that object holds
    OBJECT_NEXT    // the first object that starts after `at`, seen from its start
} ObjectMode;

// One check of the entry or markup objects against real source: the
// language, the source, which object and how it is asked for, where, and the
// text it must come to.
typedef struct ObjectCase {
    const char *language;
    const char *source;
    LanguageObject object;
    ObjectMode mode;
    const char *at;
    const char *want;
} ObjectCase;

#define E LANGUAGE_OBJECT_ENTRY
#define X LANGUAGE_OBJECT_MARKUP
#define F LANGUAGE_OBJECT_FUNCTION
#define K LANGUAGE_OBJECT_CLASS
#define P LANGUAGE_OBJECT_PARAMETER
#define M LANGUAGE_OBJECT_COMMENT
#define BASH_SRC                                                                             \
    "# c\nxs=(a b c)\ngreet() { echo \"hi $1\" x; }\ncase $x in\n  a) one;;\n  b) two;;\nesac\n"
#define CSS_SRC                                                                              \
    "a, b > i { color: red; margin: 0 }\n/* c */\n"                                           \
    "@media (x) { p { top: calc(1px, 2px); } }\n"
#define JSON_SRC "{\"a\": 1, \"b\": [1, 2], \"c\": {\"d\": null}}\n"
#define TOML_SRC                                                                             \
    "# top\ntitle = \"x\"\n\n[owner]\nname = \"a\"\ntags = [1, 2]\nopt = {k = 1, j = 2}\n\n"   \
    "[[items]]\nid = 3\n"
#define MD_SRC                                                                               \
    "# One\n\ntext\n\n## Two\n\n- a\n- b\n\n```c\nint x;\n```\n\n# Three\n"
#define C_SRC "int t[] = {10, 20, 30};\nint f(int a) { return g(a, 1 + 2); }\n"
#define GO_SRC                                                                               \
    "package main\n\nfunc f(a int, b string) {\n\tx := []int{1, 2, 3}\n"                      \
    "\tm := map[string]int{\"a\": 1, \"b\": 2}\n\tg(a, b)\n}\n"
#define JAVA_SRC                                                                             \
    "class A {\n  int[] xs = {1, 2, 3};\n  void f(int a, String b) { g(a, b); }\n"            \
    "  enum E { RED, GREEN }\n}\n"
#define JS_SRC                                                                               \
    "const a = [1, 2, 3];\nconst o = { x: 1, y, ...z };\nf(a, o);\n"                          \
    "const el = <div className=\"a\"><b>hi</b><br/></div>;\n"
#define TS_SRC                                                                               \
    "type P = { a: number; b: string };\nenum E { X, Y }\n"                                   \
    "const t: [number, string] = [1, \"s\"];\nfunction f(a: number, b?: string) {}\n"
#define LUA_SRC                                                                              \
    "local t = { 1, 2; x = 3 }\nprint(t, f(1, 2))\nlocal function g(a, b) end\n"
#define PY_SRC                                                                               \
    "xs = [1, 2, 3]\nd = {\"a\": 1, \"b\": 2}\nt = (1, 2)\n"                                   \
    "def f(a, b=2, *args):\n    return g(a, key=b)\n"
#define RUST_SRC                                                                             \
    "fn f(a: i32, b: &str) {\n    let v = [1, 2, 3];\n    let p = P { x: 1, y };\n"           \
    "    g(a, b);\n}\nenum E { A, B(i32) }\nstruct P { x: i32, y: i32 }\n"
#define ZIG_SRC                                                                              \
    "const std = @import(\"std\");\nconst P = struct { x: i32, y: i32 };\n"                   \
    "fn f(a: i32, b: i32) void {\n    const p = P{ .x = 1, .y = 2 };\n"                      \
    "    const q: [3]i32 = .{ 1, 2, 3 };\n    g(a, b);\n}\n"
#define HTML_SRC                                                                             \
    "<!DOCTYPE html>\n<html>\n<body>\n  <p id=\"a\">hello <b>there</b></p>\n  <br></body>\n"     \
    "</html>\n"
#define OCAML_SRC                                                                            \
    "(* c *)\ntype color = Red | Green | Blue\n"                                             \
    "module M = struct let xs = [1; 2; 3] end\n"                                             \
    "let rec even n = n = 0 || odd (n - 1)\nand odd n = n <> 0 && even (n - 1)\n"            \
    "let p = { x = 1; y = 2 }\nlet t = (10, 20)\nlet v = f 1 2\n"
#define OCAML_IFACE_SRC                                                                      \
    "(* sig *)\ntype t = { x : int; y : string }\nval greet : int -> string\n"

static const ObjectCase OBJECT_CASES[] = {
    {"c", C_SRC, E, OBJECT_AROUND, "20", "20,"},
    {"c", C_SRC, E, OBJECT_INSIDE, "20", "20"},
    {"c", C_SRC, E, OBJECT_AROUND, "30", "30"},
    {"c", C_SRC, E, OBJECT_NEXT, "10", "20,"},
    {"c", C_SRC, E, OBJECT_AROUND, "1 + 2", "1 + 2"},
    {"c", C_SRC, E, OBJECT_AROUND, "int a", "int a"},
    {"c", C_SRC, X, OBJECT_NEXT, "int t", NULL},

    {"go", GO_SRC, E, OBJECT_AROUND, "2, 3", "2,"},
    {"go", GO_SRC, E, OBJECT_AROUND, "\"b\": 2", "\"b\": 2"},
    {"go", GO_SRC, E, OBJECT_INSIDE, "\"a\": 1", "\"a\": 1"},
    {"go", GO_SRC, E, OBJECT_NEXT, "1, 2", "2,"},
    {"go", GO_SRC, E, OBJECT_AROUND, "b string", "b string"},

    {"java", JAVA_SRC, E, OBJECT_AROUND, "2, 3", "2,"},
    {"java", JAVA_SRC, E, OBJECT_AROUND, "String b", "String b"},
    {"java", JAVA_SRC, E, OBJECT_AROUND, "RED", "RED,"},
    {"java", JAVA_SRC, E, OBJECT_INSIDE, "GREEN", "GREEN"},
    {"java", JAVA_SRC, E, OBJECT_NEXT, "RED", "GREEN"},

    {"javascript", JS_SRC, E, OBJECT_AROUND, "2, 3", "2,"},
    {"javascript", JS_SRC, E, OBJECT_AROUND, "x: 1", "x: 1,"},
    {"javascript", JS_SRC, E, OBJECT_INSIDE, "x: 1", "x: 1"},
    {"javascript", JS_SRC, E, OBJECT_AROUND, "y,", "y,"},
    {"javascript", JS_SRC, E, OBJECT_AROUND, "...z", "...z"},
    {"javascript", JS_SRC, E, OBJECT_AROUND, "a, o", "a,"},
    {"javascript", JS_SRC, X, OBJECT_AROUND, "className", "<div className=\"a\"><b>hi</b><br/></div>"},
    {"javascript", JS_SRC, X, OBJECT_INSIDE, "className", "<b>hi</b><br/>"},
    {"javascript", JS_SRC, X, OBJECT_AROUND, "hi", "<b>hi</b>"},
    {"javascript", JS_SRC, X, OBJECT_INSIDE, "hi", "hi"},
    {"javascript", JS_SRC, X, OBJECT_AROUND, "br", "<br/>"},
    {"javascript", JS_SRC, X, OBJECT_NEXT, "<div", "<b>hi</b>"},

    {"typescript", TS_SRC, E, OBJECT_AROUND, "a: number;", "a: number;"},
    {"typescript", TS_SRC, E, OBJECT_AROUND, "b: string }", "b: string"},
    {"typescript", TS_SRC, E, OBJECT_AROUND, "X,", "X,"},
    {"typescript", TS_SRC, E, OBJECT_INSIDE, "string]", "string"},
    {"typescript", TS_SRC, E, OBJECT_AROUND, "1, \"s\"", "1,"},
    {"typescript", TS_SRC, E, OBJECT_AROUND, "a: number,", "a: number,"},
    {"typescript", TS_SRC, X, OBJECT_NEXT, "type P", NULL},

    {"lua", LUA_SRC, E, OBJECT_AROUND, "1, 2;", "1,"},
    {"lua", LUA_SRC, E, OBJECT_AROUND, "2; x", "2;"},
    {"lua", LUA_SRC, E, OBJECT_INSIDE, "x = 3", "x = 3"},
    {"lua", LUA_SRC, E, OBJECT_AROUND, "2))", "2"},
    {"lua", LUA_SRC, E, OBJECT_AROUND, "b)", "b"},

    {"python", PY_SRC, E, OBJECT_AROUND, "2, 3", "2,"},
    {"python", PY_SRC, E, OBJECT_AROUND, "\"a\": 1", "\"a\": 1,"},
    {"python", PY_SRC, E, OBJECT_INSIDE, "\"b\": 2", "\"b\": 2"},
    {"python", PY_SRC, E, OBJECT_AROUND, "b=2", "b=2,"},
    {"python", PY_SRC, E, OBJECT_AROUND, "key=b", "key=b"},
    {"python", PY_SRC, E, OBJECT_AROUND, "1, 2)", "1,"},

    {"rust", RUST_SRC, E, OBJECT_AROUND, "2, 3", "2,"},
    {"rust", RUST_SRC, E, OBJECT_AROUND, "x: 1", "x: 1,"},
    {"rust", RUST_SRC, E, OBJECT_AROUND, "y }", "y"},
    {"rust", RUST_SRC, E, OBJECT_AROUND, "b: &str", "b: &str"},
    {"rust", RUST_SRC, E, OBJECT_AROUND, "A,", "A,"},
    {"rust", RUST_SRC, E, OBJECT_AROUND, "x: i32,", "x: i32,"},

    {"zig", ZIG_SRC, E, OBJECT_AROUND, ".x = 1", ".x = 1,"},
    {"zig", ZIG_SRC, E, OBJECT_INSIDE, ".y = 2", ".y = 2"},
    {"zig", ZIG_SRC, E, OBJECT_AROUND, "2, 3", "2,"},
    {"zig", ZIG_SRC, E, OBJECT_AROUND, "x: i32,", "x: i32,"},
    {"zig", ZIG_SRC, E, OBJECT_AROUND, "b: i32)", "b: i32"},
    {"zig", ZIG_SRC, E, OBJECT_AROUND, "b);", "b"},

    {"bash", BASH_SRC, E, OBJECT_AROUND, "b c", "b"},
    {"bash", BASH_SRC, E, OBJECT_INSIDE, "a b", "a"},
    {"bash", BASH_SRC, E, OBJECT_AROUND, "a) one", "a) one;;"},
    {"bash", BASH_SRC, F, OBJECT_AROUND, "echo", "greet() { echo \"hi $1\" x; }"},
    {"bash", BASH_SRC, F, OBJECT_INSIDE, "echo", "{ echo \"hi $1\" x; }"},
    {"bash", BASH_SRC, P, OBJECT_AROUND, "\"hi", "\"hi $1\""},
    {"bash", BASH_SRC, P, OBJECT_AROUND, "x;", "x"},
    {"bash", BASH_SRC, M, OBJECT_AROUND, "# c", "# c"},
    {"bash", BASH_SRC, K, OBJECT_NEXT, "xs", NULL},

    {"css", CSS_SRC, E, OBJECT_AROUND, "color", "color: red;"},
    {"css", CSS_SRC, E, OBJECT_AROUND, "margin", "margin: 0"},
    {"css", CSS_SRC, E, OBJECT_AROUND, "a, b", "a,"},
    {"css", CSS_SRC, E, OBJECT_AROUND, "b >", "b > i"},
    {"css", CSS_SRC, P, OBJECT_AROUND, "1px", "1px,"},
    {"css", CSS_SRC, P, OBJECT_AROUND, "2px", "2px"},
    {"css", CSS_SRC, K, OBJECT_AROUND, "color", "a, b > i { color: red; margin: 0 }"},
    {"css", CSS_SRC, K, OBJECT_INSIDE, "color", "{ color: red; margin: 0 }"},
    {"css", CSS_SRC, K, OBJECT_AROUND, "top", "p { top: calc(1px, 2px); }"},
    {"css", CSS_SRC, K, OBJECT_AROUND, "(x)", "@media (x) { p { top: calc(1px, 2px); } }"},
    {"css", CSS_SRC, M, OBJECT_AROUND, "/*", "/* c */"},
    {"css", CSS_SRC, F, OBJECT_NEXT, "a,", NULL},

    {"json", JSON_SRC, E, OBJECT_AROUND, "\"a\"", "\"a\": 1,"},
    {"json", JSON_SRC, E, OBJECT_AROUND, "\"c\"", "\"c\": {\"d\": null}"},
    {"json", JSON_SRC, E, OBJECT_INSIDE, "\"b\"", "\"b\": [1, 2]"},
    {"json", JSON_SRC, E, OBJECT_AROUND, "1, 2", "1,"},
    {"json", JSON_SRC, E, OBJECT_AROUND, "2]", "2"},
    {"json", "[1, /* k */ 2]\n", M, OBJECT_AROUND, "/*", "/* k */"},
    {"json", JSON_SRC, F, OBJECT_NEXT, "\"a\"", NULL},

    {"toml", TOML_SRC, E, OBJECT_AROUND, "title", "title = \"x\""},
    {"toml", TOML_SRC, E, OBJECT_AROUND, "name", "name = \"a\""},
    {"toml", TOML_SRC, E, OBJECT_AROUND, "1, 2", "1,"},
    {"toml", TOML_SRC, E, OBJECT_AROUND, "2]", "2"},
    {"toml", TOML_SRC, E, OBJECT_AROUND, "k = 1", "k = 1,"},
    {"toml", TOML_SRC, E, OBJECT_INSIDE, "j = 2", "j = 2"},
    {"toml", TOML_SRC, K, OBJECT_AROUND, "name",
     "[owner]\nname = \"a\"\ntags = [1, 2]\nopt = {k = 1, j = 2}\n\n"},
    {"toml", TOML_SRC, K, OBJECT_INSIDE, "name",
     "name = \"a\"\ntags = [1, 2]\nopt = {k = 1, j = 2}"},
    {"toml", TOML_SRC, K, OBJECT_AROUND, "id =", "[[items]]\nid = 3\n"},
    {"toml", TOML_SRC, M, OBJECT_AROUND, "# top", "# top"},

    {"markdown", MD_SRC, K, OBJECT_AROUND, "text", "# One\n\ntext\n\n## Two\n\n- a\n- b\n\n```c\nint x;\n```\n\n"},
    {"markdown", MD_SRC, K, OBJECT_INSIDE, "text", "text\n\n## Two\n\n- a\n- b\n\n```c\nint x;\n```\n\n"},
    {"markdown", MD_SRC, K, OBJECT_AROUND, "- a", "## Two\n\n- a\n- b\n\n```c\nint x;\n```\n\n"},
    {"markdown", MD_SRC, E, OBJECT_AROUND, "- a", "- a\n"},
    {"markdown", MD_SRC, F, OBJECT_AROUND, "int x", "```c\nint x;\n```\n"},
    {"markdown", MD_SRC, F, OBJECT_INSIDE, "int x", "int x;\n"},

    {"html", HTML_SRC, X, OBJECT_AROUND, "id=", "<p id=\"a\">hello <b>there</b></p>"},
    {"html", HTML_SRC, X, OBJECT_INSIDE, "id=", "hello <b>there</b>"},
    {"html", HTML_SRC, X, OBJECT_AROUND, "there", "<b>there</b>"},
    {"html", HTML_SRC, X, OBJECT_INSIDE, "there", "there"},
    {"html", HTML_SRC, X, OBJECT_AROUND, "<br>", "<br>"},
    {"html", HTML_SRC, X, OBJECT_NEXT, "<body>", "<p id=\"a\">hello <b>there</b></p>"},

    {"ocaml", OCAML_SRC, E, OBJECT_AROUND, "2; 3", "2;"},
    {"ocaml", OCAML_SRC, E, OBJECT_INSIDE, "2; 3", "2"},
    {"ocaml", OCAML_SRC, E, OBJECT_AROUND, "x = 1", "x = 1;"},
    {"ocaml", OCAML_SRC, E, OBJECT_INSIDE, "y = 2", "y = 2"},
    {"ocaml", OCAML_SRC, E, OBJECT_AROUND, "10, 20", "10,"},
    {"ocaml", OCAML_SRC, E, OBJECT_AROUND, "Red", "Red |"},
    {"ocaml", OCAML_SRC, E, OBJECT_INSIDE, "Green", "Green"},
    {"ocaml", OCAML_SRC, F, OBJECT_AROUND, "n = 0", "let rec even n = n = 0 || odd (n - 1)"},
    {"ocaml", OCAML_SRC, F, OBJECT_INSIDE, "n = 0", "n = 0 || odd (n - 1)"},
    {"ocaml", OCAML_SRC, F, OBJECT_AROUND, "n <> 0", "and odd n = n <> 0 && even (n - 1)"},
    {"ocaml", OCAML_SRC, F, OBJECT_INSIDE, "n <> 0", "n <> 0 && even (n - 1)"},
    {"ocaml", OCAML_SRC, K, OBJECT_AROUND, "Green", "type color = Red | Green | Blue"},
    {"ocaml", OCAML_SRC, K, OBJECT_INSIDE, "Green", "Red | Green | Blue"},
    {"ocaml", OCAML_SRC, K, OBJECT_AROUND, "let xs", "module M = struct let xs = [1; 2; 3] end"},
    {"ocaml", OCAML_SRC, K, OBJECT_INSIDE, "let xs", "struct let xs = [1; 2; 3] end"},
    {"ocaml", OCAML_SRC, P, OBJECT_AROUND, "n = 0", NULL},
    {"ocaml", OCAML_SRC, P, OBJECT_AROUND, "1 2", "1"},
    {"ocaml", OCAML_SRC, M, OBJECT_AROUND, "(* c *)", "(* c *)"},

    {"ocaml_interface", OCAML_IFACE_SRC, F, OBJECT_AROUND, "greet", "val greet : int -> string"},
    {"ocaml_interface", OCAML_IFACE_SRC, K, OBJECT_AROUND, "x : int",
     "type t = { x : int; y : string }"},
    {"ocaml_interface", OCAML_IFACE_SRC, K, OBJECT_INSIDE, "x : int", "{ x : int; y : string }"},
    {"ocaml_interface", OCAML_IFACE_SRC, E, OBJECT_AROUND, "x : int", "x : int;"},
    {"ocaml_interface", OCAML_IFACE_SRC, M, OBJECT_AROUND, "(* sig *)", "(* sig *)"},
};

#undef E
#undef X
#undef F
#undef K
#undef P
#undef M

// Source indented as the language's indent query has it, with `unit` columns
// to a level and a tab four wide: every line with text on it must come out
// where it is. After each line that `opened` names (by text it starts with)
// an empty line must start at `want`.
typedef struct IndentSample {
    const char *language;
    i32 unit;
    const char *source;
    const char *opened[4];
    i32 want[4];
} IndentSample;

static const IndentSample INDENT_SAMPLES[] = {
    {"c", 4,
     "#include <stdio.h>\n\nstruct point {\n    int x;\n    int y;\n};\n\n"
     "static int sum(int a,\n               int b) {\n    return a + b;\n}\n\n"
     "int main(void) {\n    int t[] = {\n        1,\n        2,\n    };\n"
     "    for (int i = 0; i < 3; i++) {\n        if (i > 1) {\n"
     "            printf(\"%d\\n\", i);\n        } else {\n            sum(i,\n"
     "                t[0]);\n        }\n    }\n    switch (t[0]) {\n        case 1:\n"
     "            break;\n    }\n    return 0;\n}\n",
     {"int main", "printf", "case 1", "return 0"},
     {4, 12, 12, 4}},
    {"python", 4,
     "import os\n\n\ndef greet(name,\n          greeting=\"hi\"):\n    if name:\n"
     "        print(greeting, name)\n    elif greeting:\n        pass\n    else:\n"
     "        return None\n    items = [\n        1,\n        2,\n    ]\n"
     "    for i in items:\n        try:\n            print(i)\n"
     "        except ValueError:\n            continue\n    return name\n\n\n"
     "class A:\n    x = 1\n\n    def f(self):\n        return self.x\n",
     {"          greeting", "        return None", "            continue", "    items"},
     {4, 4, 8, 8}},
    {"lua", 2,
     "local M = {}\n\nlocal function greet(name)\n  if name then\n"
     "    print(\"hello \" .. name)\n  elseif M.x then\n    print(\"x\")\n  else\n"
     "    return nil\n  end\n  for i = 1, 3 do\n    print(i)\n  end\n  local t = {\n"
     "    a = 1,\n    b = 2,\n  }\n  return t\nend\n\nreturn M\n",
     {"local function", "  end", "  return t", NULL},
     {2, 2, 2, 0}},
    {"rust", 4,
     "use std::fmt;\n\nstruct Greeter {\n    name: String,\n}\n\nimpl Greeter {\n"
     "    fn greet(&self, other: &str) -> String {\n"
     "        let s = format!(\"{} {}\", self.name, other);\n        match s.len() {\n"
     "            0 => String::new(),\n            _ => {\n                s\n"
     "            }\n        }\n    }\n}\n\nfn main() {\n    let g = Greeter {\n"
     "        name: \"x\".to_string(),\n    };\n    println!(\n        \"{}\",\n"
     "        g.greet(\"y\")\n    );\n}\n",
     {"fn main", "        let s", NULL, NULL},
     {4, 8, 0, 0}},
    {"go", 4,
     "package main\n\nimport (\n\t\"fmt\"\n)\n\ntype point struct {\n\tx int\n\ty int\n}\n\n"
     "func greet(name string) string {\n\tswitch name {\n\tcase \"a\":\n\t\treturn \"A\"\n"
     "\tdefault:\n\t\tfmt.Println(name)\n\t}\n\tp := point{\n\t\tx: 1,\n\t}\n\t_ = p\n"
     "\treturn name\n}\n",
     {"func greet", "\t_ = p", NULL, NULL},
     {4, 4, 0, 0}},
    {"javascript", 2,
     "function greet(name) {\n  if (name) {\n    console.log(name);\n  } else {\n"
     "    return null;\n  }\n  const o = {\n    a: 1,\n    b: [\n      1,\n    ],\n  };\n"
     "  return foo(\n    o,\n  );\n}\n",
     {"function greet", "    return null", NULL, NULL},
     {2, 4, 0, 0}},
};

// Code being typed, unfinished: a line opened at the end of `source` must
// start at `want`. Where the grammar makes an error node of it all, there
// is no opinion (SYNTAX_INDENT_NONE) and the editor does as it does without
// a tree.
typedef struct IndentTyping {
    const char *language;
    i32 unit;
    const char *source;
    i32 want;
} IndentTyping;

static const IndentTyping INDENT_TYPING[] = {
    {"c", 4, "int f(void) {", 4},
    {"c", 4, "int f(void) {\n    if (x) {", SYNTAX_INDENT_NONE},
    {"c", 4, "int f(void) {\n    if (x) {\n    }", 4},
    {"c", 4, "int f(void) {\n    g(1);", 4},
    {"c", 4, "int f(void) {\n    g(1,", SYNTAX_INDENT_NONE},
    {"c", 4, "int f(void) {\n    g(1,\n      2);\n}", 0},
    {"python", 4, "def f():", 4},
    {"python", 4, "def f():\n    if x:", 8},
    {"python", 4, "def f():\n    return 1", 0},
    {"python", 4, "for x in y:\n    break", 0},
    {"lua", 2, "local function f()", 2},
    {"lua", 2, "if x then", 2},
    {"rust", 4, "fn f() {", SYNTAX_INDENT_NONE},
    {"rust", 4, "fn f() {\n    let v = vec![\n", SYNTAX_INDENT_NONE},
    {"rust", 4, "fn f() {\n    let v = 1;\n}", 0},
    {"go", 4, "func f() {", SYNTAX_INDENT_NONE},
    {"go", 4, "func f() {\n\tif x {\n\t\tg()\n\t}", 4},
    {"javascript", 2, "function f() {", 2},
    {"javascript", 2, "const o = {", SYNTAX_INDENT_NONE},
};

// A use of a name in `source`, where `at` first is, and where its definition
// is (`def` first is; NULL if it is not known); whether the use is drawn as
// a parameter; and how many places name the same thing.
typedef struct LocalCase {
    const char *language;
    const char *source;
    const char *at;
    const char *def;
    bool parameter;
    isize places;
} LocalCase;

#define C_LOCALS "int f(int count) {\n    int total = count;\n    return total + count + g;\n}\n"
#define PY_LOCALS "def greet(name):\n    msg = 'hi ' + name\n    return msg\n"
#define LUA_LOCALS "local function greet(who)\n  local msg = who\n  return msg\nend\n"
#define RUST_LOCALS "fn add(a: i32, b: i32) -> i32 {\n    let s = a + b;\n    s\n}\n"
#define GO_LOCALS "package main\n\nfunc add(a int, b int) int {\n\ts := a + b\n\treturn s\n}\n"
#define JS_LOCALS "function greet(who) {\n  const msg = who;\n  return msg;\n}\n"
#define OCAML_LOCALS "let greet who =\n  let msg = \"hi \" ^ who in\n  msg\n"

static const LocalCase LOCAL_CASES[] = {
    {"c", C_LOCALS, "count;", "count)", true, 3},
    {"c", C_LOCALS, "total +", "total =", false, 2},
    {"c", C_LOCALS, "g;", NULL, false, 0},
    {"python", PY_LOCALS, "name\n", "name)", true, 2},
    {"python", PY_LOCALS, "msg\n", "msg =", false, 2},
    {"lua", LUA_LOCALS, "who\n", "who)", true, 2},
    {"lua", LUA_LOCALS, "msg\nend", "msg =", false, 2},
    {"rust", RUST_LOCALS, "a + b", "a: i32", false, 2},
    {"rust", RUST_LOCALS, "s\n}", "s =", false, 2},
    {"go", GO_LOCALS, "a + b", "a int", false, 2},
    {"go", GO_LOCALS, "s\n}", "s :=", false, 2},
    {"javascript", JS_LOCALS, "who;", "who)", true, 2},
    {"javascript", JS_LOCALS, "msg;\n}", "msg =", false, 2},
    {"ocaml", OCAML_LOCALS, "who in", "who =", false, 2},
    {"ocaml", OCAML_LOCALS, "msg\n", "msg =", false, 2},
};

// Runs the LOCAL_CASES of the languages whose libraries are there.
static void check_locals(Languages *languages, Arena *scratch, RopePool *pool) {
    usize i;
    for (i = 0; i < ARRAY_COUNT(LOCAL_CASES); i++) {
        const LocalCase *c = &LOCAL_CASES[i];
        Language *language = languages_by_name(languages, str_from_cstr(c->language));
        const char *use = strstr(c->source, c->at);
        isize pos = use ? use - c->source : 0, count = -1;
        isize want = c->def ? strstr(c->source, c->def) - c->source : -1;
        SyntaxSpan got = {0}, *spans = NULL;
        Syntax s;
        Rope text;
        Err err = {0};
        u8 *scopes = NULL;
        bool found = false;

        arena_reset(scratch);
        CHECK(use != NULL);
        if (!language || !use || language_load(languages, language, scratch, &err) != CX_OK ||
            language->state != LANGUAGE_READY) {
            continue;
        }
        CHECK(language->locals != NULL);
        CHECK(rope_from_str(pool, str_from_cstr(c->source), &text) == CX_OK);
        syntax_init(&s, language);
        CHECK(syntax_update(&s, languages, scratch, text, 120000, NULL, &err) == CX_OK);
        CHECK(locals_definition(&s, scratch, text, pos, &found, &got) == CX_OK);
        CHECK(locals_references(&s, scratch, text, pos, &spans, &count) == CX_OK);
        CHECK(syntax_highlight(&s, scratch, text, 0, text.len, &scopes) == CX_OK && scopes);
        if ((found ? got.from : -1) != want || count != c->places ||
            (scopes && c->parameter != (scopes[pos] == SCOPE_VARIABLE_PARAMETER))) {
            fprintf(stderr, "  %s locals: \"%s\" is defined at %d, not %d; %d places, not %d\n",
                    c->language, c->at, found ? (int)got.from : -1, (int)want, (int)count,
                    (int)c->places);
            CHECK(false);
        }
        syntax_destroy(&s);
        rope_release(&text);
        if (i + 1 == ARRAY_COUNT(LOCAL_CASES) ||
            strcmp(LOCAL_CASES[i + 1].language, c->language) != 0) {
            fprintf(stderr, "  %s: locals checked\n", c->language);
        }
    }
}

// Runs the INDENT_SAMPLES and INDENT_TYPING of the languages whose libraries
// are there.
static void check_indents(Languages *languages, Arena *scratch, RopePool *pool) {
    usize i, k;
    for (i = 0; i < ARRAY_COUNT(INDENT_TYPING); i++) {
        const IndentTyping *c = &INDENT_TYPING[i];
        Language *language = languages_by_name(languages, str_from_cstr(c->language));
        SyntaxIndent got = {0};
        Syntax s;
        Rope text;
        Err err = {0};

        arena_reset(scratch);
        if (!language || language_load(languages, language, scratch, &err) != CX_OK ||
            language->state != LANGUAGE_READY) {
            continue;
        }
        CHECK(rope_from_str(pool, str_from_cstr(c->source), &text) == CX_OK);
        syntax_init(&s, language);
        CHECK(syntax_update(&s, languages, scratch, text, 120000, NULL, &err) == CX_OK);
        CHECK(syntax_indent(&s, scratch, text, text.len, -1, c->unit, (TextColumns){4, false}, &got) == CX_OK);
        if (got.column != c->want) {
            fprintf(stderr, "  %s indents: after \"%s\" at %d, not %d\n", c->language, c->source,
                    (int)got.column, (int)c->want);
            CHECK(false);
        }
        syntax_destroy(&s);
        rope_release(&text);
    }
    for (i = 0; i < ARRAY_COUNT(INDENT_SAMPLES); i++) {
        const IndentSample *c = &INDENT_SAMPLES[i];
        Language *language = languages_by_name(languages, str_from_cstr(c->language));
        isize line, lines;
        SyntaxIndent got;
        Syntax s;
        Rope text;
        Err err = {0};

        arena_reset(scratch);
        if (!language || language_load(languages, language, scratch, &err) != CX_OK ||
            language->state != LANGUAGE_READY) {
            continue;
        }
        CHECK(language->indents != NULL);
        CHECK(rope_from_str(pool, str_from_cstr(c->source), &text) == CX_OK);
        syntax_init(&s, language);
        CHECK(syntax_update(&s, languages, scratch, text, 120000, NULL, &err) == CX_OK);
        lines = rope_line_count(text);
        for (line = 0; line < lines; line++) {
            isize start = rope_line_to_byte(text, line), first = text_indent_end(text, start);
            i32 want = (i32)text_column_at(text, first, (TextColumns){4, false});
            if (first == text_line_end(text, start)) continue;
            CHECK(syntax_indent(&s, scratch, text, start, first, c->unit, (TextColumns){4, false}, &got) == CX_OK);
            if (got.column != want) {
                fprintf(stderr, "  %s indents: line %d at %d, not %d\n", c->language,
                        (int)line + 1, (int)got.column, (int)want);
                CHECK(false);
            }
        }
        for (k = 0; k < ARRAY_COUNT(c->opened) && c->opened[k]; k++) {
            const char *at = strstr(c->source, c->opened[k]);
            CHECK(at != NULL);
            if (!at) continue;
            CHECK(syntax_indent(&s, scratch, text, text_line_end(text, at - c->source), -1,
                                c->unit, (TextColumns){4, false}, &got) == CX_OK);
            if (got.column != c->want[k]) {
                fprintf(stderr, "  %s indents: after \"%s\" at %d, not %d\n", c->language,
                        c->opened[k], (int)got.column, (int)c->want[k]);
                CHECK(false);
            }
        }
        fprintf(stderr, "  %s: indents checked\n", c->language);
        syntax_destroy(&s);
        rope_release(&text);
    }
}

// Runs the OBJECT_CASES of the languages whose libraries are there. A want of
// NULL says that nothing is found.
static void check_objects(Languages *languages, Arena *scratch, RopePool *pool) {
    usize i;
    for (i = 0; i < ARRAY_COUNT(OBJECT_CASES); i++) {
        const ObjectCase *c = &OBJECT_CASES[i];
        Language *language = languages_by_name(languages, str_from_cstr(c->language));
        const char *at = strstr(c->source, c->at);
        isize pos = at ? at - c->source : 0, from = 0, to = 0;
        Syntax s;
        Rope text;
        Err err = {0};
        Str got = {0};
        bool found;

        arena_reset(scratch);
        CHECK(language && at);
        if (!language || !at || language_load(languages, language, scratch, &err) != CX_OK ||
            language->state != LANGUAGE_READY) {
            continue;
        }
        CHECK(rope_from_str(pool, str_from_cstr(c->source), &text) == CX_OK);
        syntax_init(&s, language);
        CHECK(syntax_update(&s, languages, scratch, text, 120000, NULL, &err) == CX_OK);
        if (c->mode == OBJECT_NEXT) {
            found = syntax_object_next(&s, c->object, true, pos, text.len, &from, &to);
        } else {
            found = syntax_object_around(&s, c->object, c->mode == OBJECT_INSIDE, pos, pos + 1,
                                         &from, &to);
        }
        if (!c->want) {
            CHECK(!found);
        } else {
            bool ok = found && rope_copy_str(scratch, text, from, to, &got) == CX_OK &&
                      str_eq(got, str_from_cstr(c->want));
            if (!ok) {
                fprintf(stderr, "  %s: case %d at \"%s\": found %d, [%d, %d) is \"%.*s\", not \"%s\"\n",
                        c->language, (int)i, c->at, found, (int)from, (int)to, (int)got.len,
                        (const char *)got.ptr, c->want);
            }
            CHECK(ok);
        }
        syntax_destroy(&s);
        rope_release(&text);
    }
}

// Prints the captures of a loaded language's highlight query that no scope
// stands for (they paint nothing), but for those that are not meant to
// have a colour (a pattern's own, "_name", and "none", "spell", "nospell"
// and "conceal") and for "markup.", which themes style by name. What the query lost in loading is the load's to say.
static void report_query(const Language *language) {
    const TSQuery *query = language->highlights;
    u32 id;

    if (!query) {
        fprintf(stderr, "  %s: no highlight query\n", language->name);
        return;
    }
    for (id = 0; id < language->capture_count; id++) {
        u32 len = 0;
        const char *name = ts_query_capture_name_for_id(query, id, &len);
        if (language->capture_scope[id] == SCOPE_NONE && name[0] != '_' &&
            !str_starts_with((Str){(const u8 *)name, (isize)len}, S("markup.")) &&
            !str_has_word(S("none spell nospell conceal"), (Str){(const u8 *)name, (isize)len})) {
            fprintf(stderr, "  %s: capture @%.*s has no scope\n", language->name, (int)len, name);
        }
    }
}

// Emphasis and raw blocks stand for 200 and 201, which no Scope is.
static u8 markup_scope(const void *ctx, Str capture) {
    Scope scope = scope_from_name(capture);
    (void)ctx;
    if (str_eq(capture, S("markup.italic"))) return 200;
    if (str_eq(capture, S("markup.raw.block"))) return 201;
    return (u8)scope;
}

// Markdown with its two grammars: the inline text of a paragraph is
// markdown_inline's, a fence's code is in the language it names, and one
// that names no language installed keeps the fence's colour. The languages
// have been loaded by now.
static void check_markdown_layers(Languages *languages, Arena *scratch, RopePool *pool) {
    static const char SOURCE[] = "A *word* here.\n\n```c\nint x;\n```\n\n```nosuch\nint y;\n```\n";
    Language *markdown = languages_by_name(languages, S("markdown"));
    Language *inline_text = languages_by_name(languages, S("markdown_inline"));
    Syntax s;
    Rope text;
    Err err = {0};
    u8 *scopes = NULL;

    arena_reset(scratch);
    if (!markdown || !inline_text || inline_text->state != LANGUAGE_READY ||
        markdown->state != LANGUAGE_READY) {
        fprintf(stderr, "  markdown layers: not checked, markdown or markdown_inline missing\n");
        return;
    }
    languages_set_scopes(languages, markup_scope, NULL);
    CHECK(rope_from_str(pool, str_from_cstr(SOURCE), &text) == CX_OK);
    syntax_init(&s, markdown);
    CHECK(syntax_update(&s, languages, scratch, text, 120000, NULL, &err) == CX_OK);
    CHECK(syntax_highlight(&s, scratch, text, 0, text.len, &scopes) == CX_OK && scopes);
    if (scopes) {
        CHECK(scopes[strstr(SOURCE, "word") - SOURCE] == 200);
        CHECK(scopes[strstr(SOURCE, "int x") - SOURCE] == SCOPE_TYPE_BUILTIN);
        CHECK(scopes[strstr(SOURCE, "int y") - SOURCE] == 201);
    }
    syntax_destroy(&s);
    rope_release(&text);
    languages_set_scopes(languages, NULL, NULL);
}

void test_grammars(void) {
    static Arena scratch, nodes;
    static RopePool pool;
    static Languages languages;
    LanguagesFileReport report = {0};
    Str value, extra;
    isize i, k, loaded = 0;

    CHECK(arena_init(&scratch, MB(64)) == CX_OK);
    if (os_env_get(&scratch, S("CELIX_TEST_GRAMMARS"), &value) != CX_OK || !str_eq(value, S("1"))) {
        arena_destroy(&scratch);
        return;
    }
    CHECK(arena_init(&nodes, MB(64)) == CX_OK);
    rope_pool_init(&pool, &nodes);
    languages_init(&languages);
    CHECK(languages_add_runtime_dir(&languages, S(TEST_RUNTIME_DIR)) == CX_OK);
    if (os_env_get(&scratch, S("CELIX_TEST_GRAMMAR_DIR"), &extra) == CX_OK) {
        CHECK(languages_add_runtime_dir(&languages, extra) == CX_OK);
    }
    CHECK(languages_file_load(&languages, &scratch, &report) == CX_OK && report.problems == 0);

    for (i = 0; i < languages.count; i++) {
        Language *language = &languages.items[i];
        const GrammarSample *sample = NULL;
        Syntax s;
        Rope text;
        Err err = {0};
        u8 *scopes = NULL;
        bool seen[SCOPE_COUNT] = {false};
        Status st;

        arena_reset(&scratch);
        st = language_load(&languages, language, &scratch, &err);
        if (st != CX_OK) {
            fprintf(stderr, "  %s: does not load: %s\n", language->name, err.msg);
            CHECK(false);
            continue;
        }
        if (language->state != LANGUAGE_READY) {
            fprintf(stderr, "  %s: library not in the runtime\n", language->name);
            continue;
        }
        loaded++;
        report_query(language);
        if (language->problems) {
            fprintf(stderr, "  %s: queries partly unusable: %s\n", language->name,
                    language->problems);
            CHECK(!strstr(language->problems, "textobjects.scm"));
        }
        for (k = 0; k < (isize)(sizeof SAMPLES / sizeof SAMPLES[0]); k++) {
            if (strcmp(SAMPLES[k].name, language->name) == 0) sample = &SAMPLES[k];
        }
        if (!sample) {
            fprintf(stderr, "  %s: no sample to parse\n", language->name);
            CHECK(false);
            continue;
        }
        CHECK(rope_from_str(&pool, str_from_cstr(sample->text), &text) == CX_OK);
        syntax_init(&s, language);
        CHECK(syntax_update(&s, &languages, &scratch, text, 120000, NULL, &err) == CX_OK);
        CHECK(syntax_highlight(&s, &scratch, text, 0, text.len, &scopes) == CX_OK);
        if (!scopes) {
            fprintf(stderr, "  %s: the sample was not coloured\n", language->name);
            CHECK(false);
        }
        for (k = 0; scopes && k < text.len; k++) seen[scopes[k]] = true;
        for (k = 0; scopes && k < 3; k++) {
            if (sample->want[k] == SCOPE_NONE) continue;
            if (!seen[sample->want[k]]) {
                fprintf(stderr, "  %s: no %s in the sample\n", language->name,
                        scope_name(sample->want[k]));
                CHECK(false);
            }
        }
        if (sample->fn_head) {
            const char *at = strstr(sample->text, sample->fn_anchor);
            const char *par = strstr(sample->text, sample->param);
            isize from = 0, to = 0, head_len = (isize)strlen(sample->fn_head);
            isize in_from = 0, in_to = 0;
            Str got = {0};

            CHECK(syntax_has_objects(&s) && at && par);
            if (at && syntax_has_objects(&s)) {
                isize pos = at - sample->text;
                bool found = syntax_object_around(&s, LANGUAGE_OBJECT_FUNCTION, false, pos, pos + 1,
                                                  &from, &to);
                CHECK(found && rope_copy_str(&scratch, text, from, to, &got) == CX_OK);
                if (!found || got.len < head_len ||
                    memcmp(got.ptr, sample->fn_head, (usize)head_len) != 0) {
                    fprintf(stderr, "  %s: the function around \"%s\" is [%d, %d)\n", language->name,
                            sample->fn_anchor, (int)from, (int)to);
                    CHECK(false);
                }
                found = syntax_object_around(&s, LANGUAGE_OBJECT_FUNCTION, true, pos, pos + 1,
                                             &in_from, &in_to);
                CHECK(found && in_from >= from && in_to <= to && in_to > in_from);
            }
            if (par && syntax_has_objects(&s)) {
                isize pos = par - sample->text;
                isize len = (isize)strlen(sample->param);
                bool found = syntax_object_around(&s, LANGUAGE_OBJECT_PARAMETER, true, pos, pos + 1,
                                                  &from, &to);
                if (!found || to - from != len) {
                    fprintf(stderr, "  %s: the parameter at \"%s\" is [%d, %d)\n", language->name,
                            sample->param, (int)from, (int)to);
                    CHECK(false);
                } else {
                    fprintf(stderr, "  %s: function and parameter selected\n", language->name);
                }
            }
        }
        syntax_destroy(&s);
        rope_release(&text);
    }
    fprintf(stderr, "test_grammars: %d of %d languages have a library\n", (int)loaded,
            (int)languages.count);
    CHECK(loaded > 0);
    check_objects(&languages, &scratch, &pool);
    check_indents(&languages, &scratch, &pool);
    check_locals(&languages, &scratch, &pool);
    check_markdown_layers(&languages, &scratch, &pool);

    CHECK(rope_pool_live_nodes(&pool) == 0);
    languages_destroy(&languages);
    rope_pool_destroy(&pool);
    arena_destroy(&nodes);
    arena_destroy(&scratch);
}
