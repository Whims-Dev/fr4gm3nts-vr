-- OSC resend: a button (behind the watch's dots) that sends your avatar's parameters to face tracking apps again.
--
-- VRChat sometimes logs "OSC sending failed too often, disabling for this session!" and stops telling apps like
-- BoltOn which parameters your avatar has, until it restarts. VRChat still shares them over OSCQuery, so they can be
-- read there and sent on. They're only needed once per avatar.

addon = {
    name = "OSC resend",
    description = "An OSC button on the watch: press it when face tracking stops, and your avatar's parameters are "
        .. "sent to the tracking app again. Can also do it by itself when you switch avatars.",
    version = "1.1",
    requires = "vrchat",
}

settings.define{
    { id = "auto", label = "Resend by itself", detail = "Once VRChat has turned its OSC off: then, and after each avatar switch", default = true },
}

local SETTLE = 3     -- seconds after your avatar loads (a stand-in loads just before it)
local SHOW = 5       -- seconds the result stays on the watch

local port = nil     -- VRChat's OSCQuery port
local apps = {}      -- listening apps by name, as VRChat found them
local off = false    -- VRChat turned its OSC off
local due = nil      -- when to resend by itself
local queue = {}     -- addresses still to send to
local busy = false
local said, said_at, said_bad = nil, 0, false
local last = nil     -- how the last send went, for its tile on the Buttons card

local function say(text, bad)
    said, said_at, said_bad = text, fvr.time(), bad
end

local function start(by_hand)
    if busy or #queue > 0 then
        return
    end
    if not osc then
        if by_hand then say("Needs a newer FragmentsVR", true) end
        return
    end
    if not port or not fvr.process_running("VRChat.exe") then
        if by_hand then say("VRChat isn't running", true) end
        return
    end
    for _, address in pairs(apps) do
        queue[#queue + 1] = address
    end
    if #queue == 0 and by_hand then
        say("No face tracking app found", true)
    end
end

events.on("vrchat.log", function(e)
    local m = e.message
    local p = m:match("^Advertising Service VRChat%-Client%S* of type OSCQuery on (%d+)")
    if p then -- VRChat just started
        port, apps, off, due = tonumber(p), {}, false, nil
        return
    end
    local name, address = m:match("^Found new OSC Service: (.-) at (%d+%.%d+%.%d+%.%d+:%d+)")
    if name then
        apps[name] = address
    elseif m:find("^OSC sending failed too often") then
        off = true
        due = e.time + SETTLE
    elseif off and m:find("^%[Behaviour%] Initialize %a+ Avatar VRCPlayer%[Local%]") then
        due = e.time + SETTLE
    end
end)

function on_osc_copied(sent, err)
    busy = false
    if err then
        last = "Failed"
        say(err, true)
    elseif not said_bad or fvr.time() - said_at > 1 then
        last = sent .. " sent"
        say("OSC sent: " .. sent .. " values", false)
    end
end

function on_button(id)
    if id == "osc" then
        start(true)
    end
end

function on_update()
    local now = fvr.time()
    if due and now >= due then
        due = nil
        if settings.get("auto") then
            start(false)
        end
    end
    if not busy and #queue > 0 then
        local ok, result = pcall(osc.copy, { from = port, path = "/avatar", to = table.remove(queue) })
        busy = ok and result
        if not ok then
            say("Can't send to that address", true)
        end
    end
    local running = port ~= nil and fvr.process_running("VRChat.exe")
    local info = not running and "VRChat is closed" or busy and "Sending" or last or off and "VRChat's is off" or "Ready"
    -- (more: behind the dots, as it resends by itself; star it to have it on the watch)
    watch.buttons{ { id = "osc", icon = "OSC", name = "OSC", info = info, color = "#FF7A59", active = busy, dim = not running, more = true } }
    if said and now - said_at < SHOW then
        hud.set{ { text = said, style = "badge", size = 0.8, color = said_bad and "#FF7A6B" or "#6BE38A" } }
    elseif said then
        said = nil
        hud.clear()
    end
end
