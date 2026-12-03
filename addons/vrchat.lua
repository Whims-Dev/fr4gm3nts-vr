-- VRChat: how long you've been in this instance, its world, type and player count, and
-- a People button that opens who joined and left.
--
-- From VRChat's own log lines:
--   "[Behaviour] Entering Room: SlashCo VR"                      a new world (on_world)
--   "[Behaviour] Joining wrld_...:11044~hidden(usr_...)~region(us)"  the instance and its type
--   "[Behaviour] Initialized PlayerAPI "Name" is local"          that's you
--   "[Behaviour] OnPlayerJoined Name (usr_...)"                  someone's in (you too)
--   "[Behaviour] OnPlayerLeft Name (usr_...)"                    someone left
--   "VRCApplication: HandleApplicationQuit"                      VRChat closed

addon = {
    name = "VRChat",
    description = "Time in the current instance, with the world's name, the instance type "
        .. "(Public, Friends+, Invite...) and how many people are in it. Its People button "
        .. "shows who joined and left.",
    version = "1.1",
}

local GREY = "#9AA3B5"
local SHOWN = 10 -- people listed in the panel

local world = nil      -- name of the world we're in
local joined = nil     -- when we entered this instance (Unix time, from the log)
local access = nil     -- "Public", "Friends+", ...
local region = nil     -- "US West", ...
local players = {}     -- usr_... -> name
local count = 0
local me = nil         -- your own name
local events = {}      -- { name, joined (bool), time }, oldest first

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

function on_world(name, time)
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

function on_vrchat_log(message, time)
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

function on_button(id)
    if id == "people" then
        if panel.is_open() then
            panel.hide()
        else
            panel.show(people_title(), people_lines())
        end
    end
end

function on_update()
    if not joined then
        return
    end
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
    local lines = {
        { text = world or "VRChat", size = 0.75, style = "label" },
        { text = duration(fvr.time() - joined), size = 1.7 },
    }
    if #details > 0 then
        lines[#lines + 1] = { text = table.concat(details, "  ·  "), size = 0.75, color = GREY }
    end
    lines[#lines + 1] = { text = panel.is_open() and "Hide people" or "People", style = "button", id = "people", size = 0.7 }
    hud.set(lines)
    if panel.is_open() then -- keep it current ("2m" ago moves on, people come and go)
        panel.show(people_title(), people_lines())
    end
end
