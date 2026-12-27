# Plugins

celix runs plugins written in Lua 5.4. A plugin can add commands (which
you can bind to keys and type after `:`), bind keys, react to events, read
and change the text, put marks on it, and show text in the status line.

This page is for writing plugins. If you only want to use one, the first
two sections are all you need. Every example here is run by celix's tests,
so each works as it is shown.

## Where plugins go

Plugins live in a `plugins` directory beside `config.toml` (see
[CONFIGURATION.md](CONFIGURATION.md#where-the-files-are)):

```
celix/
  config.toml
  plugins/
    hello.lua
    tree.lua
  lua/            your own modules, for require()
```

Every `.lua` file in `plugins/` is run once, in name order, after the
first frame is on the screen. Each file returns one *entry* or a list of
entries. An entry names a plugin, says when its code loads, and gives its
options, commands and keys.

Without a `plugins` directory celix starts no Lua interpreter at all.

Here is a whole plugin of your own, in `plugins/hello.lua`:

```lua
local cx = require("celix")

return {
    setup = function()
        cx.command("hello", { doc = "Say hello", nargs = "?" }, function(ctx)
            cx.notify("Hello, " .. (ctx.args[1] or "world") .. "!")
        end)
    end,
}
```

`:hello` says "Hello, world!" and `:hello celix` says "Hello, celix!". The
plugin is called `hello`, after its file.

## Entries

| Field | What it is |
|---|---|
| `[1]` | Where the plugin's code comes from: a git address. Leave it out for code of your own, which then needs `setup`. |
| `rev` | The commit to use. Needed with an address. |
| `name` | The plugin's name. Default: the last part of the address without `.git`, or the file's name for a file's only entry. Letters, digits, `_`, `-` and `.`. |
| `main` | The module to `require` to load it. Default: the name without `.celix` or `.lua`. |
| `opts` | A table handed to `setup`. |
| `schema` | Optional options schema table validating `opts` before `setup` runs. |
| `setup` | `function(opts)`, called to load the plugin. Without it, loading requires `main` and calls the `setup` of the table that gives, if it has one. |
| `cmd` | Commands that load the plugin when run: `"name"` or `{ "name", doc = "..." }`, or a list of them. |
| `keys` | Keys that load it: a list of `{ mode, keys, command, doc = "..." }`. |
| `ft` | Languages that load it when you edit a file in one: `"c"` or a list. |
| `event` | Events that load it at the first of them (see [Events](#events)): a name or a list. |
| `api` | The version of this API the plugin was written for. `celix --health` names a plugin written for another. |
| `enabled` | `false` to keep the entry and do nothing with it. |

celix fetches nothing unasked. A plugin with an address and `rev` is
looked for in the `plugins` directory of celix's data directory
(`%LOCALAPPDATA%\celix\data\plugins` on Windows,
`~/.local/share/celix/plugins` elsewhere), in a directory with the
plugin's name. Run `:plugin-install [name...]` inside the editor or
`celix --plugin install [name...]` from a shell to fetch each plugin at
its pinned commit with `git`. Its modules are in its own `lua/`
directory. One that is not yet installed is named in a message and passed
over until installed.

An entry for an installed plugin, `plugins/tree.lua`:

```lua
return {
    "https://example.org/someone/tree.celix",
    rev = "9ab2c41",
    opts = { side = "left" },
    cmd = { { "tree_toggle", doc = "Toggle the file tree" } },
    keys = { { "normal", "space t", "tree_toggle", doc = "File tree" } },
}
```

A file can hold a list of entries:

```lua
return {
    {
        name = "c_helpers",
        ft = { "c", "cpp" },
        setup = function() require("celix").notify("C helpers ready") end,
    },
    { name = "old_experiment", enabled = false, setup = function() end },
}
```

### When a plugin loads

Reading an entry costs almost nothing: celix registers the commands of
`cmd`, binds the keys of `keys`, and runs none of the plugin's code. The
code loads at the first trigger: one of those commands or keys, a file in
a language of `ft`, or an event of `event`. An entry with no trigger loads
as soon as all the files have been read.

A command of `cmd` (or one a key of `keys` names that does not exist yet)
loads the plugin and then runs what the plugin registered under that name.

## The API

Everything is in the module `celix`: `local cx = require("celix")`. Most
of it can be called only by a plugin's own code (its `setup`, and the
functions it registers), not by the code of an entry file as it is read:
what a plugin adds belongs to it.

### Commands

`cx.command(name, { doc = "...", nargs = ... }, function(ctx) ... end)`
adds a command. It is a command like the built-in ones: bind it to keys in
`config.toml` or with `:bind`, find it in the command palette, see its
`doc` in the key hints, and type it after `:` (tab completes it). The
function gets a table:

- `ctx.count`: the count typed before the command, 0 for none.
- `ctx.line`: what was typed after the name on the command line, trimmed;
  `""` when a key ran it.
- `ctx.args`: `ctx.line` split at spaces. There is no quoting: use
  `ctx.line` for text with spaces in it.

`nargs` says how many arguments the command takes: a number, `"?"` (none
or one), `"+"` (one or more) or `"*"` (any number, the default). With the
wrong number celix says so and does not call the function.

A plugin's command may have the name of a built-in command or a typed
command. It then takes that command's place, keys and all, and
`celix --health` says so.

### Keys

`cx.keys.bind(mode, keys, command, doc)` binds keys as `:bind` does;
`doc`, which may be left out, is what the key hints show.
`cx.keys.group(mode, keys, name)` names a group of keys in the hints. Keys
bound this way are bound again when the configuration is reloaded.

```lua
local cx = require("celix")

return {
    name = "wordcount",
    cmd = { { "word_count", doc = "Count words" } },
    keys = { { "normal", "space x w", "word_count", doc = "Count words" } },
    setup = function()
        cx.keys.group("normal", "space x", "Extras")
        cx.command("word_count", function()
            local words = 0
            for _ in cx.buffer.current():text():gmatch("%S+") do
                words = words + 1
            end
            cx.notify(words .. " words")
        end)
    end,
}
```

### Events

`cx.on(event, function(ev) ... end)` calls the function when the event
happens. `ev.event` is the event's name.

| Event | When | Also in `ev` |
|---|---|---|
| `buffer_opened` | A buffer was opened: a file, a new buffer, or one opened without being shown. The buffers open when plugins start count as opened then. | `buffer` |
| `buffer_saved` | A buffer was written to its file. | `buffer` |
| `buffer_closed` | A buffer was closed. Its handle can only say its `id`. | `buffer` |
| `file_type` | A buffer's language became known, or changed. | `buffer`, `language` |
| `mode_changed` | A key left the editor in another mode: `normal`, `insert`, `select`, `prompt` (the command line) or `picker`. | `mode`, `from` |
| `buffer_changed` | A buffer's text changed since the previous tick (coalesced once per frame). | `buffer`, `from`, `to` |
| `selection_changed` | The active buffer or its selection changed since the previous tick. | `buffer` |
| `focus_gained` | The terminal gained focus. | |
| `focus_lost` | The terminal lost focus. | |
| `lsp_attached` | A language server opened a buffer. | `buffer`, `server` |
| `diagnostics_changed` | Diagnostics for an open buffer were updated. | `buffer` |
| `before_quit` | The editor is about to quit cleanly. | |

Handlers run after the key that caused the event, in the order the events
happened, and for one event in the order they were added. An event caused
by a handler waits until the handlers running are done.

```lua
local cx = require("celix")
local saves = 0

return {
    name = "saves",
    event = "buffer_saved",
    setup = function()
        cx.on("buffer_saved", function(ev)
            saves = saves + 1
            cx.notify(("Saved %s (%d this session)"):format(ev.buffer:path(), saves))
        end)
    end,
}
```

This plugin loads at the first save, and its handler sees that save.

### Buffers

A buffer is a handle: `cx.buffer.current()` is the one being edited,
`cx.buffer.list()` all of them, and events give theirs. A handle stays
valid for as long as its buffer is open; using one whose buffer was closed
is an error.

A position is `{ line, column }`, both counted from 1, the column in
bytes, as Lua's string functions count: `buf:lines(l)[1]:sub(c)` is the
text from position `{ l, c }` to the end of its line. A column one past
the line's last byte is the line's end.

| Method | What it does |
|---|---|
| `buf:id()`, `buf:valid()` | The buffer's number; whether it is still open. Both work on a closed buffer's handle. |
| `buf:path()` | Its file, or `nil`. |
| `buf:language()` | Its language, or `nil` while none is known. |
| `buf:line_count()` | How many lines it has. A text that ends in a line break has an empty last line. |
| `buf:text()` | All of its text. |
| `buf:lines(first, last)` | The lines from `first` to `last` (default: `first`; past the end: the end), without their line breaks. |
| `buf:selections()` | The selections: a list of `{ anchor = position, head = position }`, and `primary`, the place in the list of the main one. |
| `buf:set_selections(list)` | Makes those the selections; `head` defaults to `anchor`, `primary` to 1. |
| `buf:edit(edits)` | Replaces text: each edit is `{ from = position, to = position, text = "..." }` (`to` defaults to `from`, `text` to `""`). All of them happen at once, as one step that `u` undoes, so positions are all in the text as it was. Two edits may not overlap. |
| `buf:modified()` | Whether the buffer has unsaved changes. |
| `buf:save()` | Writes the buffer to its file and raises `buffer_saved`. |
| `buf:close([force])` | Closes the buffer; refuses if modified unless `force` is `true`. |
| `buf:mark(ns, mark)`, `buf:clear(ns)` | See [Marks](#marks). |
| `buf:status(name, text, style)` | See [The status line](#the-status-line). |

`cx.buffer.open(path)` opens a file (or switches to it) and returns its
handle. `cx.buffer.new()` creates a new empty scratch buffer and returns
its handle.

The selections are celix's own: the text between anchor and head is
selected, and the cursor is on the character just before `head` when
`head` is after `anchor`.

```lua
local cx = require("celix")

return {
    name = "lines",
    setup = function()
        cx.command("trim_trailing", { doc = "Trim trailing blanks" }, function()
            local buf = cx.buffer.current()
            local edits = {}
            for number, line in ipairs(buf:lines(1, buf:line_count())) do
                local blanks = line:find("[ \t]+$")
                if blanks then
                    edits[#edits + 1] = { from = { number, blanks }, to = { number, #line + 1 } }
                end
            end
            buf:edit(edits)
        end)
        cx.command("select_line", { doc = "Select the cursor's line" }, function()
            local buf = cx.buffer.current()
            local selections = buf:selections()
            local line = selections[selections.primary].head[1]
            local text = buf:lines(line)[1]
            buf:set_selections({ { anchor = { line, 1 }, head = { line, #text + 1 } } })
        end)
    end,
}
```

### Marks

Marks are what a plugin draws on the text. celix keeps them and moves them
with the text as it is edited, and draws them in every frame without
asking the plugin. Each belongs to a namespace:
`cx.marks.namespace(name)` gives the plugin's namespace of that name, made
the first time. `buf:clear(ns)` takes away every mark of the namespace in
that buffer.

`buf:mark(ns, mark)` adds one; `mark` is one of:

| Mark | What is drawn |
|---|---|
| `{ line = n, sign = "x" }` | A sign in the `signs` column of the gutter. |
| `{ line = n, eol_text = "..." }` | Text after the end of the line. |
| `{ at = position, overlay = "..." }` | Text drawn over the characters from `at` on. |
| `{ from = position, to = position }` | The text between, in `style`. |

Each can have `style`, the name of a style of the theme for source text
(`"comment"`, `"keyword"`, `"string"`; see
[CONFIGURATION.md](CONFIGURATION.md#themes)), `priority` (a whole number,
0 by default: the highest is drawn over the others) and `drop_deleted`
(`true`: the mark goes when all of its text is deleted).

```lua
local cx = require("celix")

local function mark_todos(buf, ns)
    buf:clear(ns)
    for number, line in ipairs(buf:lines(1, buf:line_count())) do
        local from, to = line:find("TODO")
        if from then
            buf:mark(ns, { from = { number, from }, to = { number, to + 1 }, style = "keyword" })
            buf:mark(ns, { line = number, sign = "!", style = "keyword" })
        end
    end
end

return {
    name = "todo",
    setup = function()
        local ns = cx.marks.namespace("todo")
        cx.on("buffer_opened", function(ev) mark_todos(ev.buffer, ns) end)
        cx.on("buffer_saved", function(ev) mark_todos(ev.buffer, ns) end)
    end,
}
```

### The status line

`cx.status.set(name, text, style)` shows `text` in a segment of the status
line called `name`, in the theme's style `style` (which may be left out);
an empty `text` hides it. `buf:status(name, text, style)` does the same for
one buffer: each window shows the text of its buffer. A name is used one
way or the other, not both. `cx.status.remove(name)` takes the segment
away.

A segment shows where the settings `statusline-left`, `statusline-center`
or `statusline-right` put its name, or else first in the right part (see
[SETTINGS.md](SETTINGS.md)). Names are up to 32 of `a-z`, `0-9`, `.`,
`-` and `_`, starting with a letter.

```lua
local cx = require("celix")

return {
    name = "status",
    setup = function()
        cx.on("mode_changed", function(ev)
            cx.status.set("typing", ev.mode == "insert" and "typing" or "", "keyword")
        end)
        cx.on("file_type", function(ev)
            ev.buffer:status("language", "[" .. ev.language .. "]")
        end)
    end,
}
```

### Asynchronous work, processes and pickers

- `cx.timer(ms, fn [, { repeat_ms = n }])` calls `fn` after `ms`
  milliseconds (repeating every `repeat_ms` if given) and returns a handle
  with `:cancel()`.
- `cx.async(fn)` runs `fn` in a coroutine and returns its task id. Inside
  it, `cx.sleep(ms)` pauses for `ms` milliseconds, `cx.process(argv, opts)`
  waits for a child process, and `cx.ui.pick(opts)` waits for a choice.
- `cx.process(argv [, opts])` runs `argv` (a list of strings, never
  through a shell) with optional `cwd`, `stdin`, `timeout_ms` (default
  30000, 0 for none) and `on_exit(result)`. Without `on_exit` it yields
  inside `cx.async`. The result is `{ code, killed, timed_out, stdout,
  stderr }`.
- `cx.ui.pick({ title = "...", items = { ... } } [, on_choose])` opens a
  built-in picker. Each item is a string or a table with `text` (and
  optional `buffer` or `path` and `line` for preview). Without `on_choose`
  it yields inside `cx.async` and returns `item, index` (or `nil` if
  cancelled).
- `cx.ui.prompt(opts [, on_submit])` opens the editor's command line with
  `opts.prompt` and `opts.default`. Without `on_submit` it yields inside
  `cx.async` and returns the entered string (or `nil` on Escape).
- `cx.ui.menu({ items = { ... } } [, on_choose])` opens a completion-style
  list menu at the cursor. Without `on_choose` it yields inside `cx.async`.
- `cx.ui.notify(text [, level])` shows a stacked corner notification
  (`"info"`, `"warn"` or `"error"`).
- `cx.ui.popup(text [, { centred = bool }])` shows (or hides, for `""`) a
  text popup at the cursor or centred on the screen.
- `cx.ui.window(spec)` creates an immediate-mode docked panel
  (`kind = "panel"`, `side = "left" | "right" | "bottom"`, `size = n`) or
  floating window (`kind = "float"`, `position = "center" | "cursor" |
  "top_right"`, `width`, `height`) with `title`, named `actions = { name =
  "key" }`, and optional user key overrides `keys`. Methods: `:draw(fn)`,
  `:open([focus])`, `:close()`, `:focus()`, `:unfocus()`, `:visible()`,
  `:focused()`. Inside `fn(ui)`, place widgets with `ui.text(s [, style])`,
  `ui.separator([label])`, `ui.progress(frac [, label])`,
  `ui.columns(widths, fn)`, `ui.input([opts])`, `ui.list(n, row_fn)`
  (virtualized: calls `row_fn` only for visible rows),
  `ui.table(headers, n, row_fn)` and `ui.tree(nodes, row_fn)`, and check
  triggered actions with `ui.action(name)`.
- `:plugin-tasks` lists suspended coroutines, what each awaits, how long
  it has waited, and its top Lua frame.

### Data, files, regex, registers and clipboard

- `cx.json.decode(str)` and `cx.json.encode(val)` convert between JSON
  and Lua values; `cx.json.null` represents JSON `null`.
- `cx.regex.compile(pattern [, { caseless, smart_case, empty_matches }])`
  returns a PCRE2 regex with `:find(text [, from])`, `:match(text)` and
  `:find_all(text)`. `cx.regex.escape(str)` escapes a literal string.
- `cx.fs` provides `read(path)`, `write(path, text)`, `stat(path)`,
  `exists(path)`, `list(dir)`, `mkdir(path)`, `remove(path)` and `cwd()`.
- `cx.registers.get(name)` and `cx.registers.set(name, values)` read and
  write registers.
- `cx.clipboard.get([kind])` and `cx.clipboard.set(text [, kind])` access
  `"system"` (the default) or `"primary"`.

### Options schema

A plugin can validate its `opts` table with `cx.options(schema [, opts])`
(or by declaring `schema = { ... }` on its entry or `M.options = { ... }`
on its module). Each field spec accepts `type` (`"string"`, `"number"`,
`"integer"`, `"boolean"`, `"table"`, `"function"`, `"any"`), `default`,
`enum`, `min`, `max` and nested `fields`. Unknown keys or wrong values
report the entry file and option name and fall back to the default.

### Top line

`cx.topline.set(items)` sets retained styled spans on row 0 of the screen
(accepting a string or a list of strings and `{ text, style, align = "left" | "right", buffer }`
tables; clicking a span with `buffer` switches to that buffer).
`cx.topline.clear()` removes the plugin's spans.

### Language servers and diagnostics

- `cx.diagnostics.namespace(name)` returns an integer namespace owned by
  the plugin (separate from language server diagnostics).
- `buf:set_diagnostics(ns, items)` replaces that namespace's diagnostics
  on `buf` (each item takes `from`/`to` or `line`/`col`/`end_col`,
  `severity`, `message`, optional `source` and `code`) and raises
  `diagnostics_changed`; `buf:clear_diagnostics(ns)` clears them.
- `buf:diagnostics()` and `cx.diagnostics.get([buf])` list diagnostics on
  the buffer.
- `buf:uri()` returns the buffer's `file://` URI (or `nil` if unnamed).
- `buf:lsp_request(method [, params] [, opts_or_cb] [, cb])` sends a raw
  JSON-RPC request to an attached ready language server, either invoking
  `cb(result, err)` or yielding inside `cx.async` to return `result, err`.

### Syntax trees

- `buf:syntax_node(pos [, { to = pos, named = true }])` returns the
  syntax node at `pos` (or `nil` if the buffer has no tree) with fields
  `type`, `from`, `to`, `named`, `has_error`, `missing` and methods
  `:text()`, `:parent([named])`, `:children([named])`,
  `:next_sibling([named])` and `:prev_sibling([named])`.
- `buf:syntax_query(query_scm [, first_line [, last_line]])` runs an
  ad-hoc tree-sitter query over the line range and returns
  `{ { capture, type, from, to, text, pattern }, ... }`.

### Examples

The `examples/` directory contains complete working proof plugins tested
by the suite: `todo-comments.lua`, `gitsigns.lua`, `file-tree.lua`,
`trouble.lua`, `conform-lint.lua`, `flash.lua` and `session.lua`.

### Messages

`cx.notify(text, level)` says `text` on the message line; `level` is
`"info"` (the default), `"warn"` or `"error"`. Everything said is kept in
`:messages`.

`print(...)` writes to the plugin log, not to the screen.

`cx.version.api` is the version of this API (0 until the first release)
and `cx.version.celix` the editor's.

## Limits

A plugin is trusted with the whole of Lua, `io` and `os` included; it runs
on the editor's thread, so while it runs the editor waits.

- A call into a plugin that runs longer than `plugin-soft-limit` (200 ms)
  is noted in the plugin log, and you are told once that the plugin is
  slow. One that runs longer than `plugin-hard-limit` (3000 ms) is stopped.
- All plugins together may hold `plugin-memory-limit` (256 MiB); the one
  that needs more is stopped.
- An error in a command or a handler is shown on the message line, with the
  plugin's name.
- A plugin whose loading fails, or that is stopped three times, is
  switched off for the session: its marks and status segments go, its
  handlers stop, and its commands say that it is off.

## Debugging

- `:plugin-log` opens the plugin log: every error with its Lua stack, slow
  calls with where they were, what `print` wrote, and how long each plugin
  took to load. The file is `plugins.log` in celix's state directory
  (`%LOCALAPPDATA%\celix\state` on Windows, `~/.local/state/celix`
  elsewhere).
- `celix --health` loads every plugin and lists them with their state,
  the problems found in the entry files, the commands plugins replace, and
  plugins written for another version of the API.
- `:messages` lists what plugins said.

```lua
return {
    name = "debugging",
    setup = function()
        print("setup ran", 42)
    end,
}
```

This writes `debugging: setup ran 42` to the plugin log.
