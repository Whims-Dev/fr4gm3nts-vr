-- SlashCo: round timer and this round's special items, on your left wrist.
--
-- SlashCo writes its game events to VRChat's log:
--   "SLASHCO Game setup."                  a round starts
--   "2 items will spawn outside sealed rooms."  \ how many special
--   "3 items will spawn INside sealed rooms."   / items there are
--   "Assigning item SC_Item19 as: LabMeat" an item's type (the host logs these during setup,
--                                          everyone else a second later as they sync)
--   "SLASHCO Client STOP GAME"             the round ends
-- Item numbers go fuel, batteries, special items, then extras (bottles, locks) and items
-- handed to players: so the special items are the lowest-numbered ones that aren't fuel
-- or batteries, as many as the setup said.
-- If you join while a round is already running you miss the setup lines: the timer then
-- counts from when you joined (shown with a "+": the round is at least that old) and the
-- items aren't known.

addon = {
    name = "SlashCo",
    description = "Round timer and the round's special items, on your wrist. "
        .. "The final time stays up for a minute after a round ends. If you join mid-round, it also "
        .. "shows that round's slasher (you're waiting it out in the lobby, so it spoils nothing).",
    version = "1.2",
}

local SHOW_FINAL_FOR = 60 -- seconds the result stays up after a round

local GREY = "#9AA3B5"
local CYAN = "#5CE0EB"
local GOLD = "#F5BE4F"

local in_slashco = false
local round_start = nil   -- Unix time the round started (from the log line's timestamp)
local round_end = nil
local joined_late = false
local slasher = nil       -- only known when joining mid-round (see below)
local arrived = false     -- in SlashCo, no round seen yet: a running round means we joined late
local special_count = 0  -- from the setup lines
local items = {}          -- SC_Item number -> type, assigned in the first seconds of the round
local ITEM_WINDOW = 15    -- seconds after setup that item types are taken from

local function reset()
    round_start, round_end, joined_late = nil, nil, false
    special_count, items, slasher = 0, {}, nil
    hud.clear()
end

-- "The Baby x2  ·  The Rock" style lines, two item kinds per line.
local function item_lines()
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
    local lines, current = {}, {}
    for _, name in ipairs(order) do
        current[#current + 1] = counts[name] > 1 and (name .. " x" .. counts[name]) or name
        if #current == 2 then
            lines[#lines + 1] = table.concat(current, "  ·  ")
            current = {}
        end
    end
    if #current > 0 then
        lines[#lines + 1] = table.concat(current, "  ·  ")
    end
    return lines
end

function on_world(name, time)
    in_slashco = name:find("SlashCo", 1, true) ~= nil
    arrived = in_slashco
    reset()
end

function on_vrchat_log(message, time)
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
        round_start, round_end, joined_late = time, nil, false
        special_count, items, slasher = 0, {}, nil
        arrived = false
        return
    end
    local n = message:match("^(%d+) items will spawn")
    if n and round_start and not joined_late then
        special_count = special_count + tonumber(n)
        return
    end
    local id, kind = message:match("^Assigning item SC_Item(%d+) as: (.+)$")
    if id then
        if round_start and not joined_late and not round_end and time - round_start <= ITEM_WINDOW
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
    if message == "Initializing Slashers." and arrived and not round_start then
        -- A round was already running when we arrived. (The line also turns up later in a
        -- session, e.g. near a round's end: only the first one after arriving counts.)
        round_start, round_end, joined_late = time, nil, true
        special_count, items = 0, {}
        arrived = false
    elseif message == "SLASHCO Client STOP GAME" then
        arrived = false -- any round after this one starts with setup, which we'll see
        if round_start then
            round_end = time
        end
    end
end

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
            { text = "ROUND OVER", size = 0.8, color = GREY },
            { text = fvr.format_duration(round_end - round_start) .. plus, size = 2.4, color = CYAN },
        }
    else
        lines = {
            { text = joined_late and "SINCE YOU JOINED" or "SLASHCO ROUND", size = 0.8, color = GREY },
            { text = fvr.format_duration(fvr.time() - round_start) .. plus, size = 2.4 },
        }
    end
    if joined_late then
        if slasher and not round_end then
            lines[#lines + 1] = { text = "Slasher: " .. slasher, size = 0.9, color = "#F26B6B" }
        end
        lines[#lines + 1] = { text = "items: joined mid-round", size = 0.75, color = GREY }
    else
        for _, text in ipairs(item_lines()) do
            lines[#lines + 1] = { text = text, size = 0.8, color = GOLD }
        end
    end
    hud.set(lines)
end
