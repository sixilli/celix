-- Example plugin: docked file tree panel using cx.ui.window, ui.tree and cx.fs.
local cx = require("celix")

local function read_dir(dir)
    local entries = cx.fs.list(dir)
    if not entries then return {} end
    local dirs, files = {}, {}
    for _, e in ipairs(entries) do
        if e.name:sub(1, 1) ~= "." then
            local node = {
                id = dir .. "/" .. e.name,
                name = e.name,
                is_dir = e.is_dir,
            }
            if e.is_dir then
                dirs[#dirs + 1] = node
            else
                files[#files + 1] = node
            end
        end
    end
    for _, f in ipairs(files) do dirs[#dirs + 1] = f end
    return dirs
end

return {
    name = "file_tree",
    setup = function(opts)
        local root_dir = (opts and opts.root) or cx.fs.cwd() or "."
        local roots = read_dir(root_dir)
        local win = cx.ui.window({
            id = "file_tree",
            kind = "panel",
            side = "left",
            size = 28,
            title = "Files",
            actions = {
                accept = "enter",
                close = "q",
                refresh = "r",
            },
            keys = opts and opts.keys,
        })

        local function show()
            win:draw(function(ui)
                local node, toggled = ui.tree(roots, function(n, cell)
                    cell.text(n.name .. (n.is_dir and "/" or ""),
                              n.is_dir and "keyword" or "ui.text")
                end)
                if toggled and toggled.is_dir and not toggled.children then
                    toggled.children = read_dir(toggled.id)
                end
                if ui.action("accept") and node then
                    if node.is_dir then
                        if not node.children then node.children = read_dir(node.id) end
                    else
                        win:unfocus()
                        cx.buffer.open(node.id)
                    end
                elseif ui.action("refresh") then
                    roots = read_dir(root_dir)
                elseif ui.action("close") then
                    win:close()
                end
            end)
        end

        cx.command("file_tree_toggle", { doc = "Toggle file tree panel" }, function()
            if win:visible() then
                win:close()
            else
                roots = read_dir(root_dir)
                show()
            end
        end)
    end,
}
