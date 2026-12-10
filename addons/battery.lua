-- Battery: a notification when the headset, a controller or a tracker runs low.
--
-- Reads SteamVR's devices (fvr.devices(), every few seconds). Each kind of device has its own
-- level (its settings, on the Add-ons page): full body trackers often last less, so they can warn
-- later or earlier than the headset. One warning per device when it drops to its level, and a last
-- one at 5 % (if that's on); charging it, or it climbing back above its level, starts over.
-- Its notifications go in the general list (no tab of its own): addon.notifications = "general".

addon = {
    name = "Battery",
    description = "A notification when your headset, a controller or a tracker runs low. "
        .. "Each kind of device has its own level: open Settings.",
    version = "1.0",
    notifications = "general",
}

local LEVELS = { { "Off", 0 }, { "10%", 10 }, { "15%", 15 }, { "20%", 20 }, { "30%", 30 }, { "40%", 40 } }

settings.define{
    { id = "headset", label = "Headset", detail = "Warn when the headset gets this low.", default = 30, options = LEVELS },
    { id = "controller", label = "Controllers", detail = "Each controller on its own.", default = 30, options = LEVELS },
    { id = "tracker", label = "Full body trackers", detail = "Each tracker on its own (SlimeVR, Vive trackers...).", default = 15, options = LEVELS },
    { id = "last", label = "Last warning at 5%", detail = "Once more, just before it turns off.", default = true },
}

local LAST = 5     -- percent: the last warning
local REARM = 5    -- percent above its level before it can warn again (batteries wobble)
local CHECK = 5    -- seconds between looks

local warned = {}  -- device id -> "low" or "last"

local ROLES = {
    hips = "Hip tracker", chest = "Chest tracker",
    left_foot = "Left foot tracker", right_foot = "Right foot tracker",
    left_knee = "Left knee tracker", right_knee = "Right knee tracker",
    left_elbow = "Left elbow tracker", right_elbow = "Right elbow tracker",
    left_shoulder = "Left shoulder tracker", right_shoulder = "Right shoulder tracker",
}

local function name_of(d)
    if d.kind == "headset" then
        return "Headset"
    elseif d.kind == "controller" then
        return d.role == "left" and "Left controller" or d.role == "right" and "Right controller" or "A controller"
    end
    return ROLES[d.role or ""] or (d.model ~= "" and d.model or "A tracker")
end

local function check()
    local last_on = settings.get("last")
    for _, d in ipairs(fvr.devices()) do
        local level = tonumber(settings.get(d.kind)) or 0
        if d.battery and d.id ~= "" and level > 0 then
            local pct = math.floor(d.battery * 100 + 0.5)
            if d.charging or pct > level + REARM then
                warned[d.id] = nil -- charged up: it can warn again
            elseif pct <= LAST and last_on and warned[d.id] ~= "last" then
                warned[d.id] = "last"
                notify.post{ kind = "battery", tone = "problem", title = name_of(d) .. " at " .. pct .. "%",
                    body = "About to turn off: charge it now", key = "battery:" .. d.id .. ":last" }
            elseif pct <= level and not warned[d.id] then
                warned[d.id] = "low"
                notify.post{ kind = "battery", tone = "problem", title = name_of(d) .. " at " .. pct .. "%",
                    body = "Running low: charge it soon", key = "battery:" .. d.id .. ":low" }
            end
        end
    end
end

local since = CHECK -- (look right away)
function on_update(dt)
    since = since + dt
    if since >= CHECK then
        since = 0
        check()
    end
end

-- A level changed: look again now with it (a device already under the new level warns).
function on_setting(id, value)
    since = CHECK
end
