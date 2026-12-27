// The part of the plugins' API that is about the editor's text: buffers,
// marks and status segments (`cx.buffer`, `cx.marks`, `cx.status` and the
// methods of a buffer), and what the package's C functions for Lua share.
// docs/PLUGINS.md is the reference a plugin's author reads; this is how it
// is built.
//
// A buffer is a full userdata that holds the buffer's id and nothing else:
// each method looks the id up, so a handle never points at memory that may
// have gone, and a handle whose buffer is closed raises an error (but for
// `id` and `valid`).
//
// Positions are `{ line, col }`, both from 1, `col` counting bytes as Lua's
// string functions do; a column one past a line's last byte is its end.
// A position inside a character is refused.
//
// Every function here raises Lua errors only while it holds nothing: what
// it needs of the scratch arena is taken and given back between two calls
// into Lua, and a failure is raised after.
#ifndef CELIX_PLUGIN_API_INTERNAL_H
#define CELIX_PLUGIN_API_INTERNAL_H

#include "base/base.h"
#include "plugin/plugins.h"

struct lua_State;

// Raises a formatted Lua error and never returns (unlike luaL_error, which
// Lua's headers do not mark _Noreturn).
_Noreturn void api_error(struct lua_State *lua, const char *fmt, ...) PRINTF_LIKE(2, 3);

// Raises a Lua error for a failure on the C side of a function that Lua
// called.
void api_must(struct lua_State *lua, Status st);

// Scoped InterpCall.api_call attribution around C API work that re-enters Lua.
const char *api_begin_call(const Plugins *p, const char *what);
void api_end_call(const Plugins *p, const char *prev);

// The string at stack index `at`, which is one, as a view valid while it is
// on the stack.
Str api_str(struct lua_State *lua, int at);

// The plugin whose code is running. Raises an error that `what` (the
// function, "cx.command") may only be called by a plugin's code if none is:
// while an entry file is read.
Plugin *api_caller(struct lua_State *lua, const Plugins *p, const char *what);

// Pushes a handle on the buffer with id `id`.
void api_push_buffer(struct lua_State *lua, i32 id);

// True if the value at `at` is a celix.buffer userdata, writing its id to `*out_id`.
bool api_test_buffer(struct lua_State *lua, int at, i32 *out_id);

// Checks that stack index `at` is a celix.buffer userdata and returns its open
// Buffer, raising a Lua error if it is closed or not a buffer.
Buffer *api_check_buffer(struct lua_State *lua, const Plugins *p, int at);

// Validates and converts a 1-based `{ line, col }` table at stack index `at`
// into a byte offset in `text`, raising a Lua error naming `what` on failure.
isize api_check_position(struct lua_State *lua, Rope text, int at, const char *what);

// Pushes the bytes [from, to) of `text` as a Lua string.
void api_push_text(struct lua_State *lua, Rope text, isize from, isize to);

// Pushes the 1-based `{ line, col }` position of byte `at` of `text`.
void api_push_position(struct lua_State *lua, Rope text, isize at);

// Decodes `json` and pushes the resulting Lua value onto `lua`. Raises on invalid JSON.
void api_json_push_str(struct lua_State *lua, Plugins *p, Str json);

// Encodes the Lua value at stack index `idx` as JSON and pushes the string onto `lua`.
void api_json_encode_value(struct lua_State *lua, Plugins *p, int idx);

// Coroutine task wait/resume helpers (async.c) for async C APIs (e.g. LSP requests).
PluginTask *api_task_begin_wait(const Plugins *p, struct lua_State *lua, const char *awaiting);
void api_task_cancel_wait(PluginTask *task);
struct lua_State *api_task_co(const PluginTask *task);
void api_task_finish(struct lua_State *lua, PluginTask *task);
void api_task_resume(PluginTask *task, const char *what, int nargs);

// Lazily initializes `p->temp_arena` (MB(32)) without resetting it, for C
// functions that need temporary memory without holding an ArenaMark on
// `ed->scratch` across a Lua call that may raise. Callers bracket temporary
// allocations with `arena_mark` / `arena_rewind`, and top-level Lua exits
// reset `p->temp_arena`.
Arena *api_temp_arena(struct lua_State *lua, Plugins *p);

// Sets `buffer`, `marks`, `status`, and the core/system APIs in the table at
// the top of the stack (the module `celix`), and makes the buffers' metatable.
// `p` stays where it is for as long as the interpreter lives.
void api_open(struct lua_State *lua, Plugins *p);

// Clears every mark of `plugin` in every buffer and removes its status
// segments; every plugin's, for NULL.
void api_drop(Plugins *p, const Plugin *plugin);

// Opens cx.json, cx.regex, cx.fs, cx.registers, cx.clipboard on the table at
// the top of the stack.
void api_sys_open(struct lua_State *lua, Plugins *p);

// Opens cx.timer, cx.async, cx.sleep, cx.process, cx.ui.{pick,prompt,notify,popup,menu}
// on the table at the top of the stack (async.c).
void api_async_open(struct lua_State *lua, Plugins *p);

// Opens cx.ui.window on the cx.ui table (at top of stack) (ui_window.c).
void api_window_open(struct lua_State *lua, Plugins *p);

// Opens cx.topline and cx.options on the celix module table (schema.c).
void api_schema_open(struct lua_State *lua, Plugins *p);

// Clears custom top-line spans belonging to `plugin`, or all plugins if NULL.
void api_topline_drop(Plugins *p, const Plugin *plugin);

// Validates the `opts` table at `opts_idx` against `schema` at `schema_idx`,
// reporting any mistakes with `plugin->file` and the option name, and pushes
// the validated options table (with defaults filled in) onto `lua`. Returns 1.
int api_validate_opts(struct lua_State *lua, Plugins *p, const Plugin *plugin, int schema_idx,
                      int opts_idx);

// Opens cx.diagnostics and buf:{uri,diagnostics,set_diagnostics,clear_diagnostics,lsp_request}
// (api_lsp.c).
void api_lsp_open(struct lua_State *lua, Plugins *p);

// Clears plugin diagnostic sources and abandons pending Lua LSP requests for
// `plugin`, or all plugins if NULL.
void api_lsp_drop(Plugins *p, const Plugin *plugin);

// Opens buf:{syntax_node,syntax_query} on the celix.buffer metatable (api_syntax.c).
void api_syntax_open(struct lua_State *lua, Plugins *p);

// Closes and drops all plugin windows belonging to `plugin`, or all plugins if NULL.
void api_window_drop(Plugins *p, const Plugin *plugin);

// Cancels timers, abandons child processes, and drops suspended tasks (and
// plugin picker state) belonging to `plugin`, or all plugins if NULL.
void api_async_drop(Plugins *p, const Plugin *plugin);

// Checks for async completions that need polling (e.g. a closed picker that
// a coroutine was awaiting). Returns whether anything ran.
bool api_async_tick(Plugins *p);

// Resumes `co` under the plugin's InterpCall allowances, handling soft-limit
// warnings, strike counting, plugin disabling, and error messages identically
// to `enter(...)` in plugins.c.
void plugins_enter_resume(Plugins *p, Plugin *plugin, struct lua_State *co, const char *what,
                          int nargs, int *out_nresults, bool *out_yielded);

// Calls the Lua function referenced by `ref` (in LUA_REGISTRYINDEX) under the
// plugin's InterpCall allowances. Returns CX_OK on success.
MUST_CHECK Status plugins_call_ref(Plugins *p, Plugin *plugin, i32 ref, const char *what,
                                   int (*push_args)(struct lua_State *lua, void *arg), void *arg);

// Ensures `flush_log` is called after async callbacks complete.
void plugins_flush_log(Plugins *p);

// The :plugin-tasks typed/registered command.
MUST_CHECK Status plugins_cmd_tasks(const CommandContext *cc, void *user);

#endif
