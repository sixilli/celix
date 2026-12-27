-- Example plugin: external formatter and linter using cx.options, cx.process,
-- buf:edit and cx.diagnostics.
local cx = require("celix")

local SCHEMA = {
    formatter = { type = "table", default = {} },
    linter = { type = "table", default = {} },
    format_on_save = { type = "boolean", default = false },
    lint_on_save = { type = "boolean", default = false },
}

local SEVERITIES = {
    error = "error",
    err = "error",
    e = "error",
    warning = "warning",
    warn = "warning",
    w = "warning",
    info = "info",
    information = "info",
    note = "info",
    i = "info",
    hint = "hint",
    style = "hint",
    h = "hint",
}

local function clamp_pos(buf, line, col)
    local max_line = buf:line_count()
    local l = math.min(math.max(1, math.floor(line or 1)), max_line)
    local text = buf:lines(l)[1] or ""
    local c = math.min(math.max(1, math.floor(col or 1)), #text + 1)
    while c > 1 and c <= #text do
        local b = text:byte(c)
        if b >= 128 and b < 192 then
            c = c - 1
        else
            break
        end
    end
    return l, c, text
end

local function parse_diagnostics(buf, output)
    local items = {}
    for raw in (output .. "\n"):gmatch("(.-)\n") do
        local line_str = raw:gsub("\r$", "")
        local lnum, col, sev, msg = line_str:match("^(%d+):(%d+):(%a+):(.*)$")
        if lnum then
            local l, c, text = clamp_pos(buf, tonumber(lnum), tonumber(col))
            local to_c = c
            if to_c <= #text then
                to_c = to_c + 1
                while to_c <= #text do
                    local b = text:byte(to_c)
                    if b >= 128 and b < 192 then
                        to_c = to_c + 1
                    else
                        break
                    end
                end
            end
            items[#items + 1] = {
                from = { l, c },
                to = { l, to_c },
                severity = SEVERITIES[sev:lower()] or "warning",
                message = msg:match("^%s*(.-)%s*$"),
                source = "conform_lint",
            }
        end
    end
    return items
end

local function run_format(buf, cfg)
    if not buf:valid() then return end
    if #cfg.formatter == 0 then
        cx.notify("conform_lint: no formatter configured", "warn")
        return
    end
    cx.async(function()
        if not buf:valid() then return end
        local text = buf:text()
        local sels = buf:selections()
        local head = sels[sels.primary].head
        local cur_line, cur_col = head[1], head[2]
        local res, err = cx.process(cfg.formatter, { stdin = text })
        if not res then
            cx.notify("conform_lint: " .. tostring(err), "error")
            return
        end
        if res.code ~= 0 or res.stdout == text or not buf:valid() then return end
        local last_line = buf:line_count()
        local last_col = #(buf:lines(last_line)[1] or "") + 1
        buf:edit({
            { from = { 1, 1 }, to = { last_line, last_col }, text = res.stdout },
        })
        local line, col = clamp_pos(buf, cur_line, cur_col)
        buf:set_selections({ { anchor = { line, col }, head = { line, col } } })
    end)
end

local function run_lint(buf, cfg, ns)
    if not buf:valid() then return end
    if #cfg.linter == 0 then
        cx.notify("conform_lint: no linter configured", "warn")
        return
    end
    cx.async(function()
        if not buf:valid() then return end
        local res, err = cx.process(cfg.linter, { stdin = buf:text() })
        if not res then
            cx.notify("conform_lint: " .. tostring(err), "error")
            return
        end
        if not buf:valid() then return end
        local out = (res.stdout and res.stdout ~= "") and res.stdout or (res.stderr or "")
        buf:set_diagnostics(ns, parse_diagnostics(buf, out))
    end)
end

return {
    name = "conform_lint",
    setup = function(opts)
        local cfg = cx.options(SCHEMA, opts)
        local ns = cx.diagnostics.namespace("conform_lint")

        cx.command("conform_format", { doc = "Format the current buffer" }, function()
            run_format(cx.buffer.current(), cfg)
        end)

        cx.command("conform_lint", { doc = "Lint the current buffer" }, function()
            run_lint(cx.buffer.current(), cfg, ns)
        end)

        cx.on("buffer_saved", function(ev)
            if cfg.format_on_save and #cfg.formatter > 0 then
                run_format(ev.buffer, cfg)
            end
            if cfg.lint_on_save and #cfg.linter > 0 then
                run_lint(ev.buffer, cfg, ns)
            end
        end)
    end,
}
