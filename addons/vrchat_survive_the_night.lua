-- Survive the Night: time until the next dawn or nightfall, and whether Uncanny is on you.
--
-- Named vrchat_... so it sorts right after the VRChat add-on: the watch stacks add-ons by file
-- name, and these lines belong under the world's name.
--
-- Needs the VRChat add-on, which reads VRChat's log and publishes it as events.
-- A day is 13:48 and a night 16:12 (30:00 together). Each instance keeps its own schedule:
-- on Dec 7-8 the instances ran on the real clock (day from hh:03:28 and hh:33:28), but a
-- "New Monster Update" instance on Dec 8 started its day at 12:36:15, 2:47 later. So the
-- countdown follows the log: a day starts with "[GameManager] Spawning treasure" (that line
-- also comes right after you join, which is skipped). Until one is seen it guesses from the
-- real-clock schedule and says "about".
-- Uncanny: who has it. "[UncannyMonster] Ownership -> <name>" hops between players almost only at
-- night (713 night vs 4 day on Dec 8), so it seems to go to whoever it's hunting (or is nearest);
-- "Taking the monster over from X" is you claiming it. Only its owner runs its AI, so while it's
-- yours the log also has its moves: "STALK LURK -> APPROACH", "ROAM -> STALK", "INVESTIGATE -> ...".
-- Your name comes from "[UncannyMonster] STATUS local=<you>#N ...". Shown at night only.
-- (Other monsters aren't shown: Lanky only shows in the log when he grabs someone, so it can't be
-- told reliably whether he's out. Removed in 1.6 at the user's request.)
-- (The flare timer was removed in 1.8 at the user's request: firing isn't logged, so it was an
-- estimate from picking up and letting go of the gun, and putting it away unfired started one.)

addon = {
    name = "Survive the Night",
    description = "Time until dawn or nightfall, the game's clock, and whether Uncanny is on you.",
    version = "1.8",
    requires = "vrchat",
}

local PERIOD = 1800        -- a day and a night
local DAY_START = 208      -- the real-clock guess: hh:03:28, in seconds into the half hour
local JOIN_GRACE = 30      -- a treasure line this soon after joining is the join, not a day
local RESYNC = 20          -- once synced, a treasure line this close to the expected dawn nudges it
local DAY_LENGTH = 828     -- 13:48, then night until the next day
-- The game's own clock runs 24 hours per 30-minute cycle (0.8 game minutes a second). Read in game:
-- 11:15 at 3:45 into a day, night at about 19:20 -> dawn is about 8:16. Shown so it can be checked.
local GAME_DAWN = 8 * 60 + 16 -- game minutes

local TIMER = "#D8D4F0"
local GOLD = "#F5BE4F"
local GREY = "#9AA3B5"
local PINK = "#FF3D7F"
local PERI = "#8F9BFF"

local here = false
local joined_at = nil
local day_at = nil         -- a day start seen in the log (nil: not yet, guessing)
local me = nil              -- your name, as Uncanny's STATUS lines give it
local owner, owner_at = nil, nil -- who has Uncanny, and since when
local move, move_at = nil, nil   -- its latest move while you had it

local MOVES = { ["SEEK COVER"] = "hiding", LURK = "lurking", APPROACH = "coming at you", RETREAT = "backing off",
    STAND = "standing still", ROAM = "roaming", STALK = "stalking you", INVESTIGATE = "investigating", LEAVE = "leaving" }

-- Where `t` falls: is it night, how long until the change, and when this night began.
local function phase(t)
    local into = (t - (day_at or DAY_START)) % PERIOD
    if into < DAY_LENGTH then
        return false, DAY_LENGTH - into, nil
    end
    return true, PERIOD - into, t - (into - DAY_LENGTH)
end

local function reset()
    day_at = nil
    owner, owner_at, move, move_at = nil, nil, nil, nil
    hud.clear()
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
    if message:find("^%[GameManager%] Spawning treasure") then
        if joined_at and time - joined_at < JOIN_GRACE then
            return
        end
        if day_at then -- synced already: only a line close to the expected dawn counts
            local off = (time - day_at) % PERIOD
            if math.min(off, PERIOD - off) > RESYNC then
                return
            end
        end
        day_at = time
        return
    end
    if message:find("^%[UncannyMonster%] ") then
        local rest = message:sub(18)
        local name = rest:match("^STATUS local=(.-)#%d+ ")
        if name then
            me = name
            return
        end
        name = rest:match("^Ownership %-> (.+)$")
        if name or rest:find("^Taking the monster over") then
            name = name or me or "you"
            if name ~= owner then owner, owner_at, move = name, time, nil end
            return
        end
        local to = rest:match("^STALK [%u ]+ %-> ([%u ]+)$") or rest:match("^%u+ %-> ([%u ]+)$") or rest:match("^STALK %-> ([%u ]+)$")
        if to and MOVES[to] then
            move, move_at = MOVES[to], time
            if not owner or (me and owner ~= me) then owner, owner_at = me or "you", time end -- (only the owner logs moves)
        end
        return
    end
end

events.on("vrchat.world", function(e)
    here = e.name:find("Survive the Night", 1, true) ~= nil
    reset()
    joined_at = e.time
end)
events.on("vrchat.log", function(e) handle_log(e.message, e.time) end)

local GAME_RATE = 1440 / PERIOD -- game minutes per real second

-- Real seconds as a game time span (or, with `wrap`, a time of day): "5:50".
local function game_clock(seconds, wrap)
    local m = math.floor(math.max(0, seconds) * GAME_RATE + 0.5)
    if wrap then m = m % 1440 end
    return string.format("%d:%02d", m // 60, m % 60)
end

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
        { text = (night and "Until dawn" or "Until night") .. (day_at and "" or ", about"), size = 0.85, style = "label" },
        { text = game_clock(left), size = 3.0, color = TIMER },
    }
    -- The countdown is in game hours:minutes, like the game's clock; the real time left goes below.
    local into = (now - (day_at or DAY_START)) % PERIOD
    local span = night and (PERIOD - DAY_LENGTH) or DAY_LENGTH
    -- (Each "stats" line also has a plain `text`: panels before 0.1.13 don't know the style and show that.)
    local game_now = game_clock(GAME_DAWN / GAME_RATE + into, true)
    lines[#lines + 1] = { text = "Game clock " .. game_now .. ", real time " .. clock(left), style = "stats", size = 0.8,
        color = night and PERI or GOLD, chips = {
        "Game clock|" .. game_now,
        "Real time|" .. clock(left) .. "|" .. string.format("%.3f", 1 - left / span),
    } }
    -- Uncanny: on you (and what it's doing), or who it's after. Only from an owner change this night.
    if night and owner and owner_at and owner_at >= started - 5 then
        local mine = owner == "you" or owner == me
        if mine then
            local doing = move and (move:sub(1, 1):upper() .. move:sub(2)) or "Hunting you"
            lines[#lines + 1] = { text = "Uncanny is on you: " .. doing, style = "stats", size = 0.8, color = PINK, chips = { "Uncanny is on you|" .. doing } }
        else
            lines[#lines + 1] = { text = "Uncanny is after " .. owner, style = "stats", size = 0.8, color = PERI, chips = { "Uncanny is after|" .. owner } }
        end
    end
    hud.set(lines)
end
