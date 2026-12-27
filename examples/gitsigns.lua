-- Example plugin: git gutter signs, hunk navigation, and inline blame.
local cx = require("celix")

local hunk_re = cx.regex.compile("^@@ -(\\d+)(?:,(\\d+))? \\+(\\d+)(?:,(\\d+))? @@")
local num_re = cx.regex.compile("\\d+")
local hunks_by_buf = {}

local function parse_hunks(diff_out)
    local hunks = {}
    for line in (diff_out .. "\n"):gmatch("(.-)\n") do
        if hunk_re:match(line) then
            local header = line:match("^@@ (.-) @@")
            if header then
                local old_part, new_part = header:match("^(%-%S+) (%+%S+)$")
                if old_part and new_part then
                    local old_nums = num_re:find_all(old_part)
                    local new_nums = num_re:find_all(new_part)
                    local old_count = old_nums[2] and tonumber(old_nums[2].text) or 1
                    local new_start = new_nums[1] and tonumber(new_nums[1].text) or 1
                    local new_count = new_nums[2] and tonumber(new_nums[2].text) or 1
                    local kind = "~"
                    if old_count == 0 then
                        kind = "+"
                    elseif new_count == 0 then
                        kind = "-"
                    end
                    hunks[#hunks + 1] = {
                        line = math.max(1, new_start),
                        count = math.max(1, new_count),
                        kind = kind,
                    }
                end
            end
        end
    end
    return hunks
end

local function file_dir(path)
    return path:match("^(.*)[/\\][^/\\]+$")
end

local function refresh_buffer(buf, ns)
    if not buf:valid() then return end
    local path = buf:path()
    if not path or path == "" then return end
    local dir = file_dir(path)
    cx.async(function()
        local res = cx.process({ "git", "diff", "--unified=0", "HEAD", "--", path },
                               dir and { cwd = dir } or nil)
        if not res or res.code ~= 0 or not buf:valid() then return end
        buf:clear(ns)
        local hunks = parse_hunks(res.stdout)
        hunks_by_buf[buf:id()] = hunks
        local max_line = buf:line_count()
        for _, h in ipairs(hunks) do
            for offset = 0, h.count - 1 do
                local lnum = h.line + offset
                if lnum >= 1 and lnum <= max_line then
                    buf:mark(ns, {
                        line = lnum,
                        sign = h.kind,
                        style = h.kind == "+" and "string" or "keyword",
                    })
                end
            end
        end
    end)
end

local function jump_hunk(dir)
    local buf = cx.buffer.current()
    local hunks = hunks_by_buf[buf:id()]
    if not hunks or #hunks == 0 then
        cx.notify("No git hunks")
        return
    end
    local sels = buf:selections()
    local cur = sels[sels.primary].head[1]
    local target = nil
    if dir > 0 then
        for _, h in ipairs(hunks) do
            if h.line > cur then target = h.line break end
        end
        if not target then target = hunks[1].line end
    else
        for i = #hunks, 1, -1 do
            if hunks[i].line < cur then target = hunks[i].line break end
        end
        if not target then target = hunks[#hunks].line end
    end
    buf:set_selections({ { anchor = { target, 1 }, head = { target, 1 } } })
end

return {
    name = "gitsigns",
    setup = function()
        local ns = cx.marks.namespace("gitsigns")
        local blame_ns = cx.marks.namespace("gitsigns_blame")

        cx.on("buffer_opened", function(ev) refresh_buffer(ev.buffer, ns) end)
        cx.on("buffer_saved", function(ev) refresh_buffer(ev.buffer, ns) end)
        cx.on("buffer_closed", function(ev) hunks_by_buf[ev.buffer:id()] = nil end)

        cx.command("gitsigns_refresh", { doc = "Refresh git signs" }, function()
            refresh_buffer(cx.buffer.current(), ns)
        end)
        cx.command("gitsigns_next_hunk", { doc = "Next git hunk" }, function()
            jump_hunk(1)
        end)
        cx.command("gitsigns_prev_hunk", { doc = "Previous git hunk" }, function()
            jump_hunk(-1)
        end)
        cx.command("gitsigns_blame", { doc = "Blame current line" }, function()
            local buf = cx.buffer.current()
            local path = buf:path()
            if not path then return end
            local sels = buf:selections()
            local lnum = sels[sels.primary].head[1]
            local dir = file_dir(path)
            cx.async(function()
                local res = cx.process({
                    "git", "blame", "--porcelain",
                    "-L", ("%d,%d"):format(lnum, lnum), "--", path,
                }, dir and { cwd = dir } or nil)
                if not res or res.code ~= 0 or not buf:valid() then return end
                local author = res.stdout:match("\nauthor ([^\n]+)") or "unknown"
                local summary = res.stdout:match("\nsummary ([^\n]+)") or ""
                buf:clear(blame_ns)
                buf:mark(blame_ns, {
                    line = lnum,
                    eol_text = "  " .. author .. (summary ~= "" and (": " .. summary) or ""),
                    style = "comment",
                })
            end)
        end)

        for _, buf in ipairs(cx.buffer.list()) do
            refresh_buffer(buf, ns)
        end
    end,
}
