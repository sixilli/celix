-- Example plugin: highlights TODO, FIXME, HACK and NOTE comments and lists
-- them across all open buffers.
local cx = require("celix")

local pattern = cx.regex.compile("\\b(TODO|FIXME|HACK|NOTE):")

local function scan_buffer(buf, ns)
    buf:clear(ns)
    if not buf:valid() then return end
    local lines = buf:lines(1, buf:line_count())
    for lnum, line in ipairs(lines) do
        for _, m in ipairs(pattern:find_all(line)) do
            buf:mark(ns, {
                from = { lnum, m.from },
                to = { lnum, m.to + 1 },
                style = "keyword",
            })
            buf:mark(ns, {
                line = lnum,
                sign = "!",
                style = "keyword",
            })
        end
    end
end

local function collect_todos()
    local items = {}
    for _, buf in ipairs(cx.buffer.list()) do
        if buf:valid() then
            local path = buf:path() or "[scratch]"
            for lnum, line in ipairs(buf:lines(1, buf:line_count())) do
                local s, e = pattern:find(line)
                if s then
                    items[#items + 1] = {
                        text = ("%s:%d: %s"):format(path, lnum, line:sub(s)),
                        buffer = buf,
                        line = lnum,
                        col = s,
                        match_end = e,
                    }
                end
            end
        end
    end
    return items
end

return {
    name = "todo_comments",
    event = "buffer_opened",
    keys = {
        { "normal", "space x t", "todo_list", doc = "List TODO comments" },
    },
    setup = function()
        local ns = cx.marks.namespace("todo_comments")
        cx.keys.group("normal", "space x", "Extras")

        cx.on("buffer_opened", function(ev) scan_buffer(ev.buffer, ns) end)
        cx.on("buffer_changed", function(ev) scan_buffer(ev.buffer, ns) end)
        cx.on("buffer_saved", function(ev) scan_buffer(ev.buffer, ns) end)

        cx.command("todo_list", { doc = "List TODO comments" }, function()
            local items = collect_todos()
            cx.ui.pick({ title = "TODO", items = items }, function(item)
                if item.buffer:valid() then
                    if item.buffer:path() then
                        cx.buffer.open(item.buffer:path())
                    end
                    item.buffer:set_selections({
                        {
                            anchor = { item.line, item.col },
                            head = { item.line, item.match_end + 1 },
                        },
                    })
                end
            end)
        end)

        for _, buf in ipairs(cx.buffer.list()) do
            scan_buffer(buf, ns)
        end
    end,
}
