-- Survive the Night: time until the next dawn or nightfall, tonight's monsters and your flare.
--
-- Named vrchat_... so it sorts right after the VRChat add-on: the watch stacks add-ons by file
-- name, and these lines belong under the world's name.
--
-- Needs the VRChat add-on, which reads VRChat's log and publishes it as events.
-- The world's days and nights run on the real clock, the same in every instance:
--   day   from hh:03:28 and hh:33:28 (13:48 long)
--   night from hh:17:16 and hh:47:16 (16:12 long)
-- (checked against "Start Night" / "Start Day" lines, to the second). So the countdown
-- needs no log line, it's right even when you join halfway through.
-- Monster signs in the log, counted only at night:
--   "[UncannyMonster] STATUS ... active=True"        Uncanny is out
--   "[UncannyMonster] ROAM -> INVESTIGATE" etc.      Uncanny changing what it's doing
--   "[UncannyMonster] Received sync: pulse N, state S, ..."  S = 0 roam, 1 stalk,
--                                                    2 investigate (3 = gone)
--   "[Monster] GrabRagdoll ..." / "DropRagdoll ..."  Lanky (a guess: not confirmed yet)
-- Your flare: VRChat logs "Pickup object: 'Flare Gun'" when you take the gun, and the world
-- logs "[FlareProjectile] Despawn after 100 s, owner=True" when your flare burns out. Nothing
-- is logged when it's fired, so the countdown runs from the pickup (you fire within seconds).

addon = {
    name = "Survive the Night",
    description = "Time until dawn or nightfall, which monsters are out tonight, and how long your flare "
        .. "has left. Monsters show once the log gives them away; Lanky's sign is still a guess.",
    version = "1.0",
    requires = "vrchat",
}

local PERIOD = 1800        -- a day and a night
local DAY_START = 208      -- hh:03:28, in seconds into the half hour
local DAY_LENGTH = 828     -- 13:48, then night until the next day
local FLARE_LIFE = 100     -- seconds a flare burns

local TIMER = "#D8D4F0"
local PINK = "#FF3D7F"
local GOLD = "#F5BE4F"
local GREY = "#9AA3B5"

local here = false
local night_of = nil       -- when the night the monsters below were seen started
local uncanny, lanky = false, false
local flare_until = nil

-- Where `t` falls: is it night, how long until the change, and when this night began.
local function phase(t)
    local into = (t - DAY_START) % PERIOD
    if into < DAY_LENGTH then
        return false, DAY_LENGTH - into, nil
    end
    return true, PERIOD - into, t - (into - DAY_LENGTH)
end

local function reset()
    night_of, uncanny, lanky, flare_until = nil, false, false, nil
    hud.clear()
end

-- A monster sign at time `t`: kept for that night only.
local function seen(t, which)
    local night, _, started = phase(t)
    if not night then
        return
    end
    if night_of == nil or math.abs(started - night_of) > 1 then
        night_of, uncanny, lanky = started, false, false
    end
    if which == "uncanny" then uncanny = true else lanky = true end
end

local function handle_log(message, time)
    if message:find("HandleApplicationQuit", 1, true) then
        here = false
        reset()
        return
    end
    if not here then
        return
    end
    if message:find("^%[UncannyMonster%] ") then
        local rest = message:sub(18)
        if rest:find("^STATUS ") then
            if rest:find("active=True", 1, true) then seen(time, "uncanny") end
        elseif rest:find("^%u+ %-> %u+") then
            seen(time, "uncanny")
        else
            local state = rest:match("^Received sync: pulse %d+, state (%d+)")
            if state and state ~= "3" then seen(time, "uncanny") end
        end
        return
    end
    if message:find("^%[Monster%] GrabRagdoll") or message:find("^%[Monster%] DropRagdoll") then
        seen(time, "lanky")
        return
    end
    if message:find("Pickup object: 'Flare Gun'", 1, true) then
        if not flare_until or time >= flare_until then
            flare_until = time + FLARE_LIFE
        end
        return
    end
    if message:find("^%[FlareProjectile%] Despawn after") and message:find("owner=True", 1, true) then
        flare_until = nil
    end
end

events.on("vrchat.world", function(e)
    here = e.name:find("Survive the Night", 1, true) ~= nil
    reset()
end)
events.on("vrchat.log", function(e) handle_log(e.message, e.time) end)

local function clock(seconds)
    seconds = math.max(0, math.ceil(seconds))
    return string.format("%d:%02d", seconds // 60, seconds % 60)
end

function on_update()
    if not here then
        return
    end
    local now = fvr.time()
    local night, left, started = phase(now)
    local lines = {
        { text = night and "Until dawn" or "Until night", size = 0.85, style = "label" },
        { text = clock(left), size = 3.0, color = TIMER },
    }
    if night then
        local tonight = night_of and math.abs(started - night_of) <= 1
        local chips = {}
        if tonight and uncanny then chips[#chips + 1] = "Uncanny" end
        if tonight and lanky then chips[#chips + 1] = "Lanky" end
        if #chips > 0 then
            lines[#lines + 1] = { text = "", style = "chips", chips = chips, size = 1.05, color = PINK }
        else
            lines[#lines + 1] = { text = "", style = "chips", chips = { "No sign yet" }, size = 0.85, color = GREY }
        end
    end
    if flare_until and now < flare_until then
        lines[#lines + 1] = { text = "", style = "chips", chips = { "Flare " .. clock(flare_until - now) },
            size = 0.95, color = GOLD }
    end
    hud.set(lines)
end
