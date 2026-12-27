-- Example plugin: jump-label navigation using overlay marks and cx.ui.prompt.
local cx = require("celix")

local SCHEMA = {
    labels = { type = "string", default = "asdfghjklqwertyuiopzxcvbnm" },
    style = { type = "string", default = "ui.virtual.jump-label" },
}

local function place_labels(buf, ns, query, cfg)
    buf:clear(ns)
    local targets = {}
    local count = 0
    if not query or query == "" or #cfg.labels == 0 then
        return targets, 0
    end
    local lines = buf:lines(1, buf:line_count())
    for lnum, line in ipairs(lines) do
        local pos = 1
        while pos <= #line and count < #cfg.labels do
            local s, e = line:find(query, pos, true)
            if not s then break end
            count = count + 1
            local label = cfg.labels:sub(count, count)
            targets[label] = { lnum, s }
            buf:mark(ns, {
                at = { lnum, s },
                overlay = label,
                style = cfg.style,
            })
            pos = e + 1
        end
        if count >= #cfg.labels then break end
    end
    return targets, count
end

return {
    name = "flash",
    setup = function(opts)
        local cfg = cx.options(SCHEMA, opts)
        local ns = cx.marks.namespace("flash")

        cx.command("flash", { doc = "Jump to a match with overlay labels", nargs = "?" }, function(ctx)
            local buf = cx.buffer.current()
            local initial = ctx.args[1]
            cx.async(function()
                local query = initial
                if not query or query == "" then
                    query = cx.ui.prompt({ prompt = "flash: " })
                    if not query or query == "" or not buf:valid() then return end
                end
                if not buf:valid() then return end
                local targets, count = place_labels(buf, ns, query, cfg)
                if count == 0 then
                    cx.notify("flash: no matches")
                    return
                end
                local ch = cx.ui.prompt({ prompt = "flash label: " })
                if buf:valid() then buf:clear(ns) end
                local target = ch and targets[ch]
                if target and buf:valid() then
                    buf:set_selections({ { anchor = target, head = target } })
                end
            end)
        end)
    end,
}
