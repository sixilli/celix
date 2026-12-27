-- Eight realistic LazyVim-style plugin entries for startup benchmarking:
-- two eager UI/status plugins and six lazy plugins triggered by cmd, keys,
-- event, and ft.

local cx = require("celix")

return {
    -- 1. Eager statusline plugin: tracks mode and open buffers in a segment.
    {
        name = "statusline",
        opts = { label = "celix" },
        setup = function(opts)
            local mode_label = "NOR"
            local function refresh()
                local bufs = cx.buffer.list()
                cx.status.set("session_info",
                    string.format("%s %s [%d]", opts.label, mode_label, #bufs),
                    "ui.statusline")
            end
            cx.on("mode_changed", function(ev)
                mode_label = string.upper(string.sub(ev.mode or "nor", 1, 3))
                refresh()
            end)
            cx.on("buffer_opened", function() refresh() end)
            cx.command("statusline_refresh", { doc = "Refresh statusline segment" }, function()
                refresh()
            end)
            refresh()
        end,
    },

    -- 2. Eager topline / buffer-tab summary plugin.
    {
        name = "topline_tabs",
        opts = { max_tabs = 8 },
        setup = function(opts)
            local function update_tabs()
                local bufs = cx.buffer.list()
                local count = #bufs
                if count > opts.max_tabs then count = opts.max_tabs end
                cx.status.set("buf_tabs", string.format("tabs:%d", count), "ui.statusline")
            end
            cx.on("buffer_opened", function() update_tabs() end)
            cx.on("buffer_closed", function() update_tabs() end)
            cx.command("tabs_summary", { doc = "Show open buffer tab count" }, function()
                cx.notify("Open buffers: " .. #cx.buffer.list())
            end)
            update_tabs()
        end,
    },

    -- 3. Lazy file tree plugin (cmd + keys).
    {
        name = "file_tree",
        opts = { width = 32, show_hidden = false },
        cmd = {
            { "tree_toggle", doc = "Toggle file tree" },
            { "tree_reveal", doc = "Reveal current buffer in file tree" },
        },
        keys = {
            { "normal", "space e t", "tree_toggle", doc = "Toggle file tree" },
        },
        setup = function(opts)
            local open = false
            cx.command("tree_toggle", { doc = "Toggle file tree" }, function()
                open = not open
                cx.notify(open and ("Tree opened (" .. opts.width .. ")") or "Tree closed")
            end)
            cx.command("tree_reveal", { doc = "Reveal current buffer in file tree" }, function()
                local path = cx.buffer.current():path() or "[scratch]"
                cx.notify("Reveal: " .. path)
            end)
        end,
    },

    -- 4. Lazy project / fuzzy picker extension (cmd + keys).
    {
        name = "project_picker",
        opts = { patterns = { ".git", "CMakeLists.txt", "Cargo.toml" } },
        cmd = {
            { "recent_projects", doc = "List recent projects" },
        },
        keys = {
            { "normal", "space f p", "recent_projects", doc = "Recent projects" },
        },
        setup = function(opts)
            cx.command("recent_projects", { doc = "List recent projects" }, function()
                cx.notify("Project markers: " .. table.concat(opts.patterns, ", "))
            end)
        end,
    },

    -- 5. Lazy TODO/FIXME comment highlighter (event + cmd + keys).
    {
        name = "todo_comments",
        opts = { keywords = { "TODO", "FIXME", "NOTE" } },
        event = "buffer_saved",
        cmd = {
            { "todo_scan", doc = "Scan buffer for TODO comments" },
        },
        keys = {
            { "normal", "space x t", "todo_scan", doc = "Scan TODO comments" },
        },
        setup = function(opts)
            local ns = cx.marks.namespace("todo_comments")
            local function scan(buf)
                buf:clear(ns)
                local n = buf:line_count()
                local lines = buf:lines(1, n)
                local hits = 0
                for i = 1, #lines do
                    for k = 1, #opts.keywords do
                        if string.find(lines[i], opts.keywords[k], 1, true) then
                            buf:mark(ns, { line = i, sign = "!", style = "comment" })
                            hits = hits + 1
                            break
                        end
                    end
                end
                return hits
            end
            cx.on("buffer_saved", function(ev) scan(ev.buffer) end)
            cx.command("todo_scan", { doc = "Scan buffer for TODO comments" }, function()
                local hits = scan(cx.buffer.current())
                cx.notify(hits .. " TODO items found")
            end)
        end,
    },

    -- 6. Lazy diagnostics list plugin (event + cmd + keys).
    {
        name = "diagnostics_list",
        event = "diagnostics_changed",
        cmd = {
            { "trouble_toggle", doc = "Toggle diagnostics summary" },
        },
        keys = {
            { "normal", "space x x", "trouble_toggle", doc = "Diagnostics list" },
        },
        setup = function()
            local updates = 0
            cx.on("diagnostics_changed", function()
                updates = updates + 1
            end)
            cx.command("trouble_toggle", { doc = "Toggle diagnostics summary" }, function()
                cx.notify("Diagnostics updates seen: " .. updates)
            end)
        end,
    },

    -- 7. Lazy C/C++ filetype helper (ft + cmd).
    {
        name = "c_helpers",
        ft = { "c", "cpp" },
        cmd = {
            { "c_header_toggle", doc = "Toggle between C source and header" },
        },
        setup = function()
            cx.command("c_header_toggle", { doc = "Toggle between C source and header" }, function()
                local path = cx.buffer.current():path() or ""
                cx.notify("Current C file: " .. path)
            end)
        end,
    },

    -- 8. Lazy Lua development helper (ft + cmd).
    {
        name = "lua_dev",
        ft = "lua",
        cmd = {
            { "lua_buf_stats", doc = "Show Lua buffer statistics" },
        },
        setup = function()
            cx.command("lua_buf_stats", { doc = "Show Lua buffer statistics" }, function()
                local buf = cx.buffer.current()
                cx.notify("Lua lines: " .. buf:line_count())
            end)
        end,
    },
}
