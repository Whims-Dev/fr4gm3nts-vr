-- VRChat: how long you've been in this instance, its world, type and player count, and
-- a People button that opens who joined and left.
--
-- This add-on reads VRChat's log and shares it with other add-ons (so they aren't tied to the log's
-- location or format): it publishes these events, and any add-on can listen with events.on.
--   vrchat.log    { message, time, level }   every log line (time = Unix seconds, from the line's timestamp)
--   vrchat.world  { name, time }             you entered a world
-- Turn this add-on off and the ones that listen to it wait until it's back.
--
-- From VRChat's own log lines:
--   "[Behaviour] Entering Room: SlashCo VR"                      a new world (vrchat.world)
--   "[Behaviour] Joining wrld_...:11044~hidden(usr_...)~region(us)"  the instance and its type
--   "[Behaviour] Initialized PlayerAPI "Name" is local"          that's you
--   "[Behaviour] OnPlayerJoined Name (usr_...)"                  someone's in (you too)
--   "[Behaviour] OnPlayerLeft Name (usr_...)"                    someone left
--   "Received Notification: <Notification from username:Name, ... of type: boop, ..."
--                                                                friend requests, invites, invite requests, boops
--   "VRCApplication: HandleApplicationQuit"                      VRChat closed

addon = {
    name = "VRChat",
    description = "Time in the current instance, with the world's name, the instance type "
        .. "(Public, Friends+, Invite...) and how many people are in it. Its People button "
        .. "shows who joined and left (scroll it with the stick); its Alerts button lists friend "
        .. "requests, invites and boops as they arrive.",
    version = "2.0",
    provides = "vrchat",
}

local bus = events -- (this file has its own list called events below)

logs.follow{ id = "vrchat", label = "VRChat", root = "locallow", dir = "VRChat/VRChat", pattern = "output_log_*.txt" }

local GREY = "#9AA3B5"
local SHOWN = 50 -- people listed in the panel (it scrolls)
local TOAST = 45 -- seconds a new notification stays on the watch
local STALE = 120 -- notifications older than this when they arrive (VRChat re-sends them at login) are only history

local world = nil      -- name of the world we're in
local joined = nil     -- when we entered this instance (Unix time, from the log)
local access = nil     -- "Public", "Friends+", ...
local region = nil     -- "US West", ...
local players = {}     -- usr_... -> name
local count = 0
local me = nil         -- your own name
local events = {}      -- { name, joined (bool), time }, oldest first
local alerts = {}      -- { text, kind, time }, oldest first; kept across instances
local seen = {}        -- notification ids already handled

local REGIONS = { us = "US West", use = "US East", eu = "Europe", jp = "Japan" }

-- "wrld_x:123~hidden(usr_x)~region(us)" -> "Friends+", "US West"
local function describe(instance)
    local kind = "Public"
    if instance:find("~group(", 1, true) then
        local ga = instance:match("~groupAccessType%((%a+)%)")
        kind = ga == "plus" and "Group+" or ga == "members" and "Group" or "Group Public"
    elseif instance:find("~private(", 1, true) then
        kind = instance:find("~canRequestInvite", 1, true) and "Invite+" or "Invite"
    elseif instance:find("~hidden(", 1, true) then
        kind = "Friends+"
    elseif instance:find("~friends(", 1, true) then
        kind = "Friends"
    end
    local r = instance:match("~region%((%a+)%)")
    return kind, r and (REGIONS[r] or r:upper()) or nil
end

-- "21m 37s", "1h 05m": reads as a length of time, not as the clock above it.
local function duration(seconds)
    seconds = math.max(0, math.floor(seconds))
    local h, m, s = seconds // 3600, seconds // 60 % 60, seconds % 60
    if h > 0 then
        return string.format("%dh %02dm", h, m)
    end
    return string.format("%dm %02ds", m, s)
end

-- "now", "45s", "12m", "2h"
local function ago(seconds)
    if seconds < 10 then return "now" end
    if seconds < 60 then return string.format("%ds", seconds // 1) end
    if seconds < 3600 then return string.format("%dm", seconds // 60) end
    return string.format("%dh", seconds // 3600)
end

local function leave()
    world, joined, access, region = nil, nil, nil, nil
    players, count, events = {}, 0, {}
    hud.clear()
    panel.hide()
end

local function handle_world(name, time)
    -- Entering a world: a fresh instance, an empty player list and no history yet.
    world, joined = name, time
    players, count, events = {}, 0, {}
end

local function remember(name, came, time)
    if name == me then
        return
    end
    events[#events + 1] = { name = name, joined = came, time = time }
    if #events > 50 then
        table.remove(events, 1)
    end
end

-- Unix time of a UTC date (VRChat writes notification times in UTC).
local function utc(mo, d, y, h, mi, s)
    y = mo <= 2 and y - 1 or y
    local era = y // 400
    local yoe = y - era * 400
    local doy = (153 * (mo + (mo > 2 and -3 or 9)) + 2) // 5 + d - 1
    local doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
    return (era * 146097 + doe - 719468) * 86400 + h * 3600 + mi * 60 + s
end

local KINDS = {
    friendRequest = { icon = "+", color = "#5CE0EB", what = "sent a friend request" },
    invite        = { icon = ">", color = "#6BE38A", what = "invited you" },
    requestInvite = { icon = "?", color = "#F5BE4F", what = "wants to join you" },
    boop          = { icon = "o", color = "#F58FD0", what = "booped you" },
}

local function notified(message, time)
    local who = message:match("^Received Notification: <Notification from username:(.-), sender user id:")
    local kind, id = message:match(" of type: (%a+), id: (%S+),")
    local info = kind and KINDS[kind]
    if not who or not info or seen[id] then
        return -- (group announcements and the like aren't shown)
    end
    seen[id] = true
    local mo, d, y, h, mi, s = message:match("created at: (%d+)/(%d+)/(%d+) (%d+):(%d+):(%d+) UTC")
    local made = mo and utc(tonumber(mo), tonumber(d), tonumber(y), tonumber(h), tonumber(mi), tonumber(s)) or time
    local text = (who ~= "" and who or "Someone") .. " " .. info.what
    local where = message:match("worldName=(.-),%s*inviteMessage") or message:match("worldName=(.-)}}")
    if kind == "invite" and where then
        text = text .. " to " .. where
    end
    alerts[#alerts + 1] = { text = text, kind = kind, time = made, fresh = not fvr.replaying and time - made < STALE }
    if #alerts > 40 then
        table.remove(alerts, 1)
    end
end

local function handle_log(message, time)
    if message:sub(1, 21) == "Received Notification" then
        notified(message, time)
        return
    end
    if message:find("HandleApplicationQuit", 1, true) then
        leave()
        return
    end
    local instance = message:match("^%[Behaviour%] Joining (wrld_%S+)")
    if instance then
        access, region = describe(instance)
        return
    end
    local local_name = message:match('^%[Behaviour%] Initialized PlayerAPI "(.-)" is local')
    if local_name then
        me = local_name
        -- You join before VRChat says which player is you: take yourself back out.
        for i = #events, 1, -1 do
            if events[i].name == me then
                table.remove(events, i)
            end
        end
        return
    end
    local name, id = message:match("^%[Behaviour%] OnPlayerJoined (.-) %((usr_[%w%-]+)%)")
    if id then
        if not players[id] then
            players[id] = name
            count = count + 1
            remember(name, true, time)
        end
        return
    end
    name, id = message:match("^%[Behaviour%] OnPlayerLeft (.-) %((usr_[%w%-]+)%)")
    if id and players[id] then
        players[id] = nil
        count = count - 1
        remember(name, false, time)
    end
end

-- A log line looks like "2026.11.28 21:49:41 Debug      -  message"; the extra lines of a multi-line
-- entry have no header and share the previous line's time.
local last_time = 0

local function split_line(line)
    local y, mo, d, h, mi, s = line:match("^(%d%d%d%d)%.(%d%d)%.(%d%d) (%d%d):(%d%d):(%d%d) ")
    local dash = y and line:find(" -  ", 20, true)
    if dash then
        last_time = os.time({ year = tonumber(y), month = tonumber(mo), day = tonumber(d),
            hour = tonumber(h), min = tonumber(mi), sec = tonumber(s) })
        local level = line:sub(21, dash - 1):gsub("%s+$", "")
        return line:sub(dash + 4), last_time, level
    end
    return line, last_time, ""
end

local ROOM = "[Behaviour] Entering Room: "

-- Every line of the followed log arrives here (the current file's contents first, then new lines).
function on_log_line(source, line)
    local message, time, level = split_line(line)
    if message:sub(1, #ROOM) == ROOM then
        local name = message:sub(#ROOM + 1)
        bus.emit("vrchat.world", { name = name, time = time })
        handle_world(name, time)
    end
    bus.emit("vrchat.log", { message = message, time = time, level = level })
    handle_log(message, time)
end

-- The People panel: who came and went here, newest first.
local function people_lines()
    local lines = {}
    for i = #events, math.max(1, #events - SHOWN + 1), -1 do
        local e = events[i]
        lines[#lines + 1] = {
            text = e.name, style = "item", size = 0.8,
            icon = e.joined and "+" or "-",
            right = ago(fvr.time() - e.time),
            color = not e.joined and GREY or nil,
        }
    end
    if #lines == 0 then
        lines[1] = { text = "No one has come or gone yet.", size = 0.8, color = GREY }
    end
    return lines
end

local function people_title()
    return "People  ·  " .. count .. " here"
end

-- The Alerts panel: friend requests, invites and boops, newest first.
local function alert_lines()
    local lines = {}
    for i = #alerts, 1, -1 do
        local a = alerts[i]
        lines[#lines + 1] = {
            text = a.text, style = "item", size = 0.8,
            icon = KINDS[a.kind].icon, right = ago(fvr.time() - a.time),
            color = fvr.time() - a.time > 3600 and GREY or nil,
        }
    end
    if #lines == 0 then
        lines[1] = { text = "Nothing yet.", size = 0.8, color = GREY }
    end
    return lines
end

local function show_panel(id)
    if id == "alerts" then
        panel.show("Alerts  ·  " .. #alerts, alert_lines(), "alerts")
    else
        panel.show(people_title(), people_lines(), "people")
    end
end

-- People and Alerts are separate panels: both can be open at once.
function on_button(id)
    if panel.is_open(id) then
        panel.hide(id)
    else
        show_panel(id)
    end
end

function on_update()
    local lines = {}
    if joined then
        local details = {}
        if access then
            details[#details + 1] = access
        end
        if count > 0 then
            details[#details + 1] = count == 1 and "just you" or (count .. " people")
        end
        if region then
            details[#details + 1] = region
        end
        lines[#lines + 1] = { text = world or "VRChat", size = 0.75, style = "label" }
        lines[#lines + 1] = { text = duration(fvr.time() - joined), size = 1.7 }
        if #details > 0 then
            lines[#lines + 1] = { text = table.concat(details, "  ·  "), size = 0.75, color = GREY }
        end
    end
    -- New notifications ride the watch for a little while (newest two).
    local shown = 0
    for i = #alerts, 1, -1 do
        local a = alerts[i]
        if a.fresh and fvr.time() - a.time < TOAST and shown < 2 then
            lines[#lines + 1] = { text = a.text, size = 0.75, style = "badge", color = KINDS[a.kind].color }
            shown = shown + 1
        end
    end
    if joined then
        lines[#lines + 1] = { text = panel.is_open("people") and "Hide people" or "People", style = "button", id = "people", size = 0.7 }
    end
    if #alerts > 0 then
        lines[#lines + 1] = { text = panel.is_open("alerts") and "Hide alerts" or "Alerts", style = "button", id = "alerts", size = 0.7 }
    end
    if #lines > 0 then
        if not joined then -- not in a world (or VRChat is closed): say what this is instead of only a button
            table.insert(lines, 1, { text = "VRChat", size = 0.75, style = "label" })
        end
        hud.set(lines)
    else
        hud.clear()
    end
    for _, id in ipairs({ "people", "alerts" }) do -- keep them current ("2m" ago moves on, people come and go)
        if panel.is_open(id) then
            show_panel(id)
        end
    end
end
