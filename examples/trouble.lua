-- Example plugin: bottom problems/items list panel using cx.ui.window and ui.table.
local cx = require("celix")

local marker_re = cx.regex.compile("\\b(TODO|FIXME|ERROR):")

local function collect_items()
    local items = {}
    for _, buf in ipairs(cx.buffer.list()) do
        if buf:valid() then
            local name = buf:path() or "[scratch]"
            local short = name:match("[^/\\]+$") or name
            for lnum, line in ipairs(buf:lines(1, buf:line_count())) do
                local s, e = marker_re:find(line)
                if s then
                    items[#items + 1] = {
                        file = short,
                        line = lnum,
                        col = s,
                        match_end = e,
                        text = line:sub(s),
                        buffer = buf,
                    }
                end
            end
        end
    end
    return items
end

return {
    name = "trouble",
    setup = function(opts)
        local items = {}
        local win = cx.ui.window({
            id = "trouble",
            kind = "panel",
            side = "bottom",
            size = 8,
            title = "Trouble",
            actions = {
                accept = "enter",
                close = "q",
                refresh = "r",
            },
            keys = opts and opts.keys,
        })

        local function show()
            win:draw(function(ui)
                local headers = {
                    { title = "File", width = 16 },
                    { title = "Line", width = 6 },
                    { title = "Message", width = 0 },
                }
                local idx = ui.table(headers, #items, function(i, row)
                    local it = items[i]
                    row.cell(it.file, "type")
                    row.cell(tostring(it.line), "number")
                    row.cell(it.text, "ui.text")
                end)
                if ui.action("accept") and idx and items[idx] then
                    local it = items[idx]
                    if it.buffer:valid() then
                        if it.buffer:path() then cx.buffer.open(it.buffer:path()) end
                        it.buffer:set_selections({
                            {
                                anchor = { it.line, it.col },
                                head = { it.line, it.match_end + 1 },
                            },
                        })
                    end
                    win:unfocus()
                elseif ui.action("refresh") then
                    items = collect_items()
                elseif ui.action("close") then
                    win:close()
                end
            end)
        end

        cx.command("trouble_toggle", { doc = "Toggle trouble panel" }, function()
            if win:visible() then
                win:close()
            else
                items = collect_items()
                show()
            end
        end)
    end,
}
