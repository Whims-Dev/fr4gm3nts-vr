-- SlimeVR: a button on the watch (next to the performance button) that is lit while SlimeVR
-- is running and grayed out when it isn't. Press it to start SlimeVR (through Steam).
--
-- Uses watch.buttons (the round buttons), fvr.process_running and fvr.launch_steam.

addon = {
    name = "SlimeVR",
    description = "A SlimeVR button on the watch: lit while SlimeVR is open, grayed out when it "
        .. "isn't. Press it to start SlimeVR.",
    version = "1.0",
}

local APP_ID = 3245490       -- SlimeVR's Steam app id
local EXE = "SlimeVR.exe"    -- its window (the server runs inside it)
local STARTING = 30          -- seconds to show "starting" after pressing it

local started = nil          -- when we pressed it

local function draw()
    local running = fvr.process_running(EXE)
    local starting = not running and started and fvr.time() - started < STARTING
    -- While it starts, the button blinks.
    local lit = running or (starting and math.floor(fvr.time() * 2) % 2 == 0)
    watch.buttons({
        { id = "slimevr", icon = "@slimevr", active = lit, dim = not lit },
    })
    if running then
        started = nil
    end
end

function on_button(id)
    if id == "slimevr" and not fvr.process_running(EXE) then
        if fvr.launch_steam(APP_ID) then
            started = fvr.time()
        end
        draw()
    end
end

function on_update()
    draw()
end
