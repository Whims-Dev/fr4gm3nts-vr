-- SlashCo: round timer and this round's special items, on your left wrist.
--
-- Needs the VRChat add-on, which reads VRChat's log and publishes it as events (vrchat.log, vrchat.world).
-- SlashCo writes its game events to VRChat's log:
--   "SLASHCO Game setup."                  a round starts
--   "2 items will spawn outside sealed rooms."  \ how many special
--   "3 items will spawn INside sealed rooms."   / items there are
--   "Assigning item SC_Item19 as: LabMeat" an item's type (the host logs these during setup,
--                                          everyone else a second later as they sync)
--   "DMG TAKEN; raw: 3"                    you're hit (negative: healed), followed by
--   "Current user health: 7"               your health after it
--   "Player Deathed."                      you died (the round goes on for the others)
--   "Helicopter escape processing. . ."    the helicopter's been called
--   "SLASHCO Client STOP GAME"             the round ends
-- Item numbers go fuel, batteries, special items, then extras (bottles, locks) and items
-- handed to players: so the special items are the lowest-numbered ones that aren't fuel
-- or batteries, as many as the setup said.
-- A DEMON class slasher brings three of its own item into the round, which would give the slasher away:
-- an item there are three of isn't named, only shown as "DEMON items hidden".
-- If you join while a round is already running you miss the setup lines: the timer then
-- counts from when you joined (shown with a "+": the round is at least that old) and the
-- items aren't known.

addon = {
    name = "SlashCo",
    description = "Round timer and the round's special items, on your wrist, plus your health, "
        .. "when the helicopter was called and when you died. "
        .. "The final time stays up for a minute after a round ends. If you join mid-round, it also "
        .. "shows that round's slasher (you're waiting it out in the lobby, so it spoils nothing).",
    version = "2.2",
    requires = "vrchat", -- the VRChat add-on reads VRChat's log and passes it on (events.on below)
}

local CLOCK_DELAY = 3.5    -- seconds from "Initializing Slashers." to the game's own clock starting (measured by eye in game)
local SHOW_FINAL_FOR = 60 -- seconds the result stays up after a round

local GREY = "#9AA3B5"
local HIDDEN = "#6B7283"
local CYAN = "#5CE0EB"
local GOLD = "#F5BE4F"
local RED = "#F26B6B"
local ORANGE = "#F5A04A"
local SHOW_CHANGE_FOR = 4 -- seconds a hit or heal shows next to your health

local in_slashco = false
local round_start = nil   -- Unix time the round started (from the log line's timestamp)
local setup_at = nil      -- when "SLASHCO Game setup." came (items are assigned right after)
local starting = false    -- set up, but the round's clock hasn't started yet (see below)
local round_end = nil
local joined_late = false
local slasher = nil       -- only known when joining mid-round (see below)
local arrived = false     -- in SlashCo, no round seen yet: a running round means we joined late
local special_count = 0  -- from the setup lines
local items = {}          -- SC_Item number -> type, assigned in the first seconds of the round
local DEMON_COUNT = 3     -- this many of one special item: a DEMON slasher's, not named
local ITEMS_AFTER = 6     -- seconds after setup before any are shown: they arrive one by one, so the first
                          -- ones of three would give it away
local ITEM_WINDOW = 15    -- seconds after setup that item types are taken from
local health = nil        -- only logged when it changes, so unknown until the first hit or heal
local change, change_at = 0, nil -- the last hit (+) or heal (-), shown next to health briefly
local died_at = nil       -- round time you died; the round (and its timer) carries on without you
local heli_at = nil       -- when the helicopter was called

local function forget_round_events()
    health, change, change_at, died_at, heli_at = nil, 0, nil, nil, nil
end

local function reset()
    round_start, round_end, joined_late = nil, nil, false
    setup_at, starting = nil, false
    special_count, items, slasher = 0, {}, nil
    forget_round_events()
    hud.clear()
end

-- Health in the colors of SlashCo's own wrist menu: you spawn with 10, it goes up to 15
-- (20 with the perk for it).
local function health_color(hp)
    if hp <= 2 then return "#FE5D1C" end  -- critical
    if hp <= 4 then return "#FDF482" end  -- hurt
    if hp <= 6 then return "#E7E9C2" end  -- scathed
    if hp <= 8 then return "#8AC087" end  -- stable
    if hp <= 10 then return "#32FD00" end -- ok
    if hp <= 15 then return "#7D97F6" end -- sated
    return "#C126FD"                      -- oversated
end

-- The special items as chips: "The Baby ×2", "The Rock", ... and whether a DEMON slasher's items were
-- left out (see the top).
local function item_chips()
    local counts, order = {}, {}
    local ids = {}
    for id in pairs(items) do
        ids[#ids + 1] = id
    end
    table.sort(ids)
    if special_count > 0 then
        -- The lowest-numbered ones are the special items; the rest are extras.
        local kept = {}
        for i = 1, math.min(special_count, #ids) do
            kept[i] = ids[i]
        end
        ids = kept
    end
    for _, id in ipairs(ids) do
        local name = items[id]
        if not counts[name] then
            order[#order + 1] = name
            counts[name] = 0
        end
        counts[name] = counts[name] + 1
    end
    local chips, hidden = {}, false
    for _, name in ipairs(order) do
        if counts[name] >= DEMON_COUNT then
            hidden = true
        else
            chips[#chips + 1] = counts[name] > 1 and (name .. " ×" .. counts[name]) or name
        end
    end
    return chips, hidden
end

local function handle_world(name, time)
    in_slashco = name:find("SlashCo", 1, true) ~= nil
    arrived = in_slashco
    reset()
end

local function handle_log(message, time)
    if message:find("HandleApplicationQuit", 1, true) then
        in_slashco = false -- VRChat closed: whatever round was going isn't anymore
        reset()
        return
    end
    if not in_slashco then
        return
    end
    if message == "SLASHCO Game setup." then
        -- A round you're in: never carry over a slasher name from one you waited out.
        -- Its clock starts a few seconds later, when the slasher is placed (below).
        round_start, round_end, joined_late = time, nil, false
        setup_at, starting = time, true
        special_count, items, slasher = 0, {}, nil
        forget_round_events()
        arrived = false
        return
    end
    -- Your health, logged as a pair whenever it changes: "DMG TAKEN; raw: 3" then
    -- "Current user health: 7". Healing (a Glass Bottle, say) is negative damage.
    local dmg = message:match("^DMG TAKEN; raw: (%-?%d+)")
    if dmg then
        if round_start and not round_end then
            change, change_at = tonumber(dmg), time
        end
        return
    end
    local hp = message:match("^Current user health: (%d+)")
    if hp then
        if round_start and not round_end then
            health = tonumber(hp)
        end
        return
    end
    if message == "Player Deathed." then
        if round_start and not round_end and not died_at then
            died_at = time
        end
        return
    end
    -- (Generator progress isn't shown: SlashCo logs a fuel pour or battery only on the client
    -- controlling that item at the time, so one round showed every pour and no battery,
    -- another every battery and no pour. The helicopter call below is the reliable signal.)
    if message:find("^Helicopter escape processing") then
        if round_start and not round_end and not heli_at then
            heli_at = time
        end
        return
    end
    local n = message:match("^(%d+) items will spawn")
    if n and round_start and not joined_late then
        special_count = special_count + tonumber(n)
        return
    end
    local id, kind = message:match("^Assigning item SC_Item(%d+) as: (.+)$")
    if id then
        if round_start and not joined_late and not round_end and time - (setup_at or round_start) <= ITEM_WINDOW
            and kind ~= "Fuel" and kind ~= "Battery" then
            items[tonumber(id)] = kind
        end
        return
    end
    -- Joining mid-round, VRChat syncs the running round's slasher to you and logs its
    -- object name ("All 1 bunches for SlasherBorgmire collected"). You're waiting in the
    -- lobby then, not playing that round, so showing it spoils nothing. SlashCo keeps the
    -- slasher secret from players in the round, and this never shows it to them: the line
    -- only counts after a mid-round join, and it's forgotten when the round ends.
    local name = message:match("^All %d+ bunches for Slasher(%w+) collected")
    if name then
        if (joined_late or arrived) and not round_end then -- only for a round we joined late
            slasher = name
        end
        return
    end
    if message == "Initializing Slashers." and starting then
        -- The slasher being placed, ~3 s after setup: that's when SlashCo's own round clock
        -- starts (checked in game against its clock).
        if time - setup_at <= 15 then
            round_start = time + CLOCK_DELAY
        end
        starting = false
        return
    end
    if message == "Initializing Slashers." and arrived and not round_start then
        -- A round was already running when we arrived. (The line also turns up later in a
        -- session, e.g. near a round's end: only the first one after arriving counts.)
        round_start, round_end, joined_late = time, nil, true
        special_count, items = 0, {}
        arrived = false
    elseif message == "SLASHCO Client STOP GAME" then
        arrived = false -- any round after this one starts with setup, which we'll see
        starting = false
        if round_start then
            round_end = time
        end
    end
end

events.on("vrchat.world", function(e) handle_world(e.name, e.time) end)
events.on("vrchat.log", function(e) handle_log(e.message, e.time) end)

function on_update()
    if not round_start then
        return
    end
    local plus = joined_late and "+" or ""
    local lines
    if round_end then
        if fvr.time() - round_end > SHOW_FINAL_FOR then
            reset()
            return
        end
        lines = {
            { text = "Round over", size = 0.75, style = "label", color = CYAN },
            { text = fvr.format_duration(round_end - round_start) .. plus, size = 2.6, color = CYAN },
        }
    else
        local elapsed = starting and 0 or math.max(0, fvr.time() - round_start)
        -- Orange from 20 minutes, red from 25.
        local tint = elapsed >= 25 * 60 and RED or (elapsed >= 20 * 60 and ORANGE or nil)
        lines = {
            { text = joined_late and "Since you joined" or "SlashCo round", size = 0.75, style = "label" },
            { text = fvr.format_duration(elapsed) .. plus, size = 2.6, color = tint },
        }
    end
    if heli_at and not round_end then
        lines[#lines + 1] = { text = "Helicopter called  " .. fvr.format_duration(fvr.time() - heli_at) .. " ago",
            size = 0.8, style = "badge", color = CYAN }
    end
    if died_at then
        lines[#lines + 1] = { text = "You died at " .. fvr.format_duration(died_at - round_start) .. plus,
            size = 0.8, style = "badge", color = RED }
    elseif health and not round_end then
        local text = "Health " .. health
        local recent = change_at and fvr.time() - change_at < SHOW_CHANGE_FOR and change ~= 0
        if recent then
            text = text .. (change < 0 and ("  +" .. -change) or ("  -" .. change))
        end
        lines[#lines + 1] = { text = text, size = 0.8, style = "badge", color = health_color(health) }
    end
    if joined_late then
        if slasher and not round_end then
            lines[#lines + 1] = { text = "Slasher: " .. slasher, size = 0.8, style = "badge", color = RED }
        end
        lines[#lines + 1] = { text = "Items unknown: joined mid-round", size = 0.7, color = GREY }
    elseif setup_at and fvr.time() - setup_at >= ITEMS_AFTER then
        local chips, hidden = item_chips()
        if #chips > 0 then
            lines[#lines + 1] = { text = "", size = 0.7, style = "chips", color = GOLD, chips = chips }
        end
        if hidden then
            lines[#lines + 1] = { text = "", size = 0.7, style = "chips", color = HIDDEN, chips = { "DEMON items hidden" } }
        end
    end
    hud.set(lines)
end
