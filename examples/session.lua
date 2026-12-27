-- Example plugin: save and restore open buffers and cursor positions as JSON.
local cx = require("celix")

local SCHEMA = {
    file = { type = "string", default = "celix-session.json" },
    save_on_quit = { type = "boolean", default = true },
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
    return l, c
end

local function save_session(cfg)
    local buffers = {}
    for _, buf in ipairs(cx.buffer.list()) do
        if buf:valid() then
            local p = buf:path()
            if p and p ~= "" then
                local sels = buf:selections()
                local sel = sels[sels.primary]
                buffers[#buffers + 1] = {
                    path = p,
                    anchor = sel.anchor,
                    head = sel.head,
                    line = sel.head[1],
                    col = sel.head[2],
                }
            end
        end
    end
    local current = cx.buffer.current()
    local active = (current and current:valid()) and current:path() or nil
    local dir = cfg.file:match("^(.*)[/\\][^/\\]+$")
    if dir and dir ~= "" and not cx.fs.exists(dir) then
        cx.fs.mkdir(dir)
    end
    local encoded = cx.json.encode({
        buffers = buffers,
        active = active,
    })
    local ok, err = cx.fs.write(cfg.file, encoded)
    if not ok then
        cx.notify("session: failed to save: " .. tostring(err), "error")
    end
end

local function restore_session(cfg)
    local raw, err = cx.fs.read(cfg.file)
    if not raw then
        cx.notify("session: cannot read " .. cfg.file .. ": " .. tostring(err), "warn")
        return
    end
    local ok, data = pcall(cx.json.decode, raw)
    if not ok or type(data) ~= "table" then
        cx.notify("session: invalid session file", "error")
        return
    end
    if type(data.buffers) == "table" then
        for _, entry in ipairs(data.buffers) do
            if type(entry) == "table" and type(entry.path) == "string" and cx.fs.exists(entry.path) then
                local opened, buf = pcall(cx.buffer.open, entry.path)
                if opened and buf and buf:valid() then
                    local al, ac, hl, hc
                    if type(entry.anchor) == "table" and type(entry.head) == "table" then
                        al, ac = clamp_pos(buf, entry.anchor[1], entry.anchor[2])
                        hl, hc = clamp_pos(buf, entry.head[1], entry.head[2])
                    else
                        al, ac = clamp_pos(buf, entry.line, entry.col)
                        hl, hc = al, ac
                    end
                    buf:set_selections({ { anchor = { al, ac }, head = { hl, hc } } })
                end
            end
        end
    end
    if type(data.active) == "string" and cx.fs.exists(data.active) then
        pcall(cx.buffer.open, data.active)
    end
end

return {
    name = "session",
    setup = function(opts)
        local cfg = cx.options(SCHEMA, opts)

        cx.command("session_save", { doc = "Save open buffers to the session file" }, function()
            save_session(cfg)
        end)

        cx.command("session_restore", { doc = "Restore open buffers from the session file" }, function()
            restore_session(cfg)
        end)

        if cfg.save_on_quit then
            cx.on("before_quit", function()
                save_session(cfg)
            end)
        end
    end,
}
