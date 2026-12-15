-- One plugin of the user's own, loaded at its command: `celix --health`
-- loads it all the same, to say whether it works.
return {
    name = "hello",
    cmd = { { "hello_say", doc = "Say hello" } },
    setup = function()
        local cx = require("celix")
        cx.command("hello_say", function() cx.notify("hello") end)
    end,
}
