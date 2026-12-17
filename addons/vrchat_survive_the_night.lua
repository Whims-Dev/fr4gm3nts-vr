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
-- also comes right after you join, which is skipped), and Uncanny's "LEAVE -> ROAM" (nightfall) and
-- "... -> LEAVE" (dawn) lines sync it too, when they're logged. Until one is seen it guesses from the real-clock
-- schedule and says "about" (2026-12-08 22:22 join: the guess was ~2 game hours out; 2026-12-09 12:37 join:
-- 1:08 out). While it's guessing, two buttons move the guess 15 game minutes at a time, to match the clock in the
-- world; the first dawn or nightfall in the log still takes over.
-- Uncanny: who has it. "[UncannyMonster] Ownership -> <name>" hops between players almost only at
-- night (713 night vs 4 day on Dec 8), so it seems to go to whoever it's hunting (or is nearest);
-- "Taking the monster over from X" is you claiming it. Only its owner runs its AI, so while it's
-- yours the log also has its moves: "STALK LURK -> APPROACH", "ROAM -> STALK", "INVESTIGATE -> ...".
-- Your name comes from "[UncannyMonster] STATUS local=<you>#N ...". Shown at night only.
-- When the player who has it leaves, VRChat hands it to someone else in the same second (2026-12-09 13:55:27:
-- Lyssia00 left, "Ownership -> <you>", then no moves at all): that's a handover, not a hunt, so it's not shown
-- (from 1.12; if it then moves on you, the move lines show it).
-- What it's doing comes to everyone every ~2 s at night: "Received sync: pulse N, state S, pos (...)" (and the owner's
-- "Sending pulse N, state S"). Matched against the owner's move lines (Dec 8-9 logs): 0 = ROAM, 1 = STALK (LURK,
-- APPROACH, STAND, SEEK COVER), 2 = INVESTIGATE, 3 = LEAVE. It changes hands almost only in state 1, so it goes to
-- whoever it stalks. From 1.13 "on you / "after X" needs state 1; otherwise it says what it's doing (2026-12-09 14:58: it
-- had gone to Sprinki while stalking, then investigated, and the watch still said "after Sprinki").
-- (Other monsters aren't shown: Lanky only shows in the log when he grabs someone, so it can't be
-- told reliably whether he's out. Removed in 1.6 at the user's request.)
-- From 1.14 it also posts a notification (notify.post) when Uncanny turns to you: it pops up in front of you
-- (the panel's Notifications page has the switch). Once per hunt: not again until it's been off you for a minute.
-- (The flare timer was removed in 1.8 at the user's request: firing isn't logged, so it was an
-- estimate from picking up and letting go of the gun, and putting it away unfired started one.)

addon = {
    name = "Survive the Night",
    description = "Time until dawn or nightfall, the game's clock, and whether Uncanny is on you "
        .. "(with a notification in front of you when it turns to you).",
    version = "1.15",
    requires = "vrchat",
}

local PERIOD = 1800        -- a day and a night
-- The real-clock guess: hh:06:15 and hh:36:15, in seconds into the half hour. The group instance (96194) ran
-- on hh:03:28 on Dec 7 and early Dec 8, then on hh:06:15 from Dec 8 12:36 on (the 22:22 join: game 0:30 at
-- 22:26:30 = dawn 22:06:13). Add-ons can't save anything between sessions, so it's the latest seen.
local DAY_START = 375
local JOIN_GRACE = 60      -- treasure lines this soon after joining are the join, not a day (seen 10-33 s after)
local NIGHT_QUIET = 120    -- no running Uncanny lines this long = it was day
local RESYNC = 20          -- once synced, a treasure line this close to the expected dawn nudges it
local DAY_LENGTH = 828     -- 13:48, then night until the next day
-- The game's own clock runs 24 hours per 30-minute cycle (0.8 game minutes a second). Read in game:
-- 11:15 at 3:45 into a day, night at about 19:20 -> dawn is about 8:16. Shown so it can be checked.
local GAME_DAWN = 8 * 60 + 16 -- game minutes
local NUDGE = 15 * PERIOD / 1440 -- a button press: 15 game minutes, in real seconds

local TIMER = "#D8D4F0"
local GOLD = "#F5BE4F"
local GREY = "#9AA3B5"
local PINK = "#FF3D7F"
local PERI = "#8F9BFF"

local here = false
local joined_at = nil
local held_at = nil         -- a dawn that disagreed with day_at, waiting for a second opinion
local running_at = nil      -- his last STATUS / sync / pulse line (only at night)
local day_at = nil         -- a day start seen in the log (nil: not yet, guessing)
local guess_at = DAY_START  -- the guessed day start while day_at is nil (the buttons move it)
local me = nil              -- your name, as Uncanny's STATUS lines give it
local owner, owner_at = nil, nil -- who has Uncanny, and since when
local move, move_at = nil, nil   -- its latest move while you had it
local left_name, left_at = nil, nil -- the last player to leave (an owner leaving hands Uncanny on)
local HANDOVER = 3           -- an ownership change this soon after its owner left is a handover
local state, state_at = nil, nil -- what Uncanny is doing (0 roam, 1 stalk, 2 investigate, 3 leave), from the sync lines
local STATE_FRESH = 10        -- seconds a state line counts for
local STATES = { [0] = "Roaming", [2] = "Investigating", [3] = "Leaving" }

if notify then -- (panels before 0.1.14 have no notifications: the rest still works there)
    notify.kinds{ { id = "uncanny", label = "Uncanny is on you", popup = true } }
end
local ON_YOU_AGAIN = 60       -- seconds off you before a new hunt gets its own notification
local RECENT = 30             -- seconds: what says it's on you must be this new (not replayed from before)
local on_you_since = nil      -- when it turned to you (nil: it isn't on you)
local off_you_at = nil        -- when it last stopped being on you

local MOVES = { ["SEEK COVER"] = "hiding", LURK = "lurking", APPROACH = "coming at you", RETREAT = "backing off",
    STAND = "standing still", ROAM = "roaming", STALK = "stalking you", INVESTIGATE = "investigating", LEAVE = "leaving" }

-- Where `t` falls: is it night, how long until the change, and when this night began.
local function phase(t)
    local into = (t - (day_at or guess_at)) % PERIOD
    if into < DAY_LENGTH then
        return false, DAY_LENGTH - into, nil
    end
    return true, PERIOD - into, t - (into - DAY_LENGTH)
end

local function reset()
    day_at, held_at, running_at = nil, nil, nil
    guess_at = DAY_START
    owner, owner_at, move, move_at = nil, nil, nil, nil
    state, state_at = nil, nil
    on_you_since, off_you_at = nil, nil
    hud.clear()
end

-- A dawn seen in the log. Once synced, only one close to the expected dawn nudges it.
-- A dawn seen in the log. Once synced, one close to the expected dawn nudges it; one that disagrees is held,
-- and if the next one agrees with it instead, that wins (so a wrong sync can't stick: 2026-12-08 23:08:22 a
-- second join treasure line, 33 s after joining, was taken for dawn and real dawns were then ignored).
local function near(a, b)
    local off = (a - b) % PERIOD
    return math.min(off, PERIOD - off) <= RESYNC
end

local function sync(dawn)
    if day_at and not near(dawn, day_at) then
        if not (held_at and near(dawn, held_at)) then
            held_at = dawn
            return
        end
    end
    day_at, held_at = dawn, nil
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
    local gone = message:match("^%[Behaviour%] OnPlayerLeft (.-) %(usr_")
    if gone then
        left_name, left_at = gone, time
        return
    end
    -- The world's own "Start Day" / "Start Night" lines: the exact dawn and nightfall, logged by everyone (owner or
    -- not) on every change (Dec 7-9 logs; 14:04:50 day -> 14:18:38 night = DAY_LENGTH). They win outright. Right
    -- after joining it logs the phase you joined in (20:23:07, 12 s in), which isn't a change, so not then. Uncanny's
    -- own lines below can be missing all session (2026-12-09 20:22: none at all, so the clock never synced).
    local start = message:match("^Start (%a+)%s*$")
    if start == "Day" or start == "Night" then
        if not (joined_at and time - joined_at < JOIN_GRACE) then
            day_at, held_at = (start == "Day") and time or time - DAY_LENGTH, nil
        end
        return
    end
    if message:find("^%[GameManager%] Spawning treasure") then
        if not (joined_at and time - joined_at < JOIN_GRACE) then
            sync(time)
        end
        return
    end
    if message:find("^%[UncannyMonster%] ") then
        local rest = message:sub(18)
        -- His LEAVE moves are the instance's day and night, logged by everyone (owner or not):
        -- "LEAVE -> ROAM" only ever at nightfall, exactly DAY_LENGTH after dawn, and "<move> -> LEAVE" at dawn
        -- (all 13 in the Dec 7-8 logs, three schedules). Not every night logs them.
        -- His running lines (STATUS, Received sync, Sending pulse) only come at night: the first one after a
        -- quiet day is nightfall, exactly DAY_LENGTH after dawn (all 18 in the Dec 7-8 logs; 23:46:37 = dawn
        -- 23:32:49 + 13:48 in instance 04242, which logged no LEAVE). Right after joining at night they just
        -- start (seen ~16 s in), so not then. "Ownership -> X" can't be used: it also comes by day.
        if rest:find("^STATUS ") or rest:find("^Received sync") or rest:find("^Sending pulse") then
            if (not running_at or time - running_at > NIGHT_QUIET) and not (joined_at and time - joined_at < JOIN_GRACE) then
                sync(time - DAY_LENGTH)
            end
            running_at = time
            local st = rest:match("^Received sync: pulse %d+, state (%d+)") or rest:match("^Sending pulse %d+, state (%d+)")
            if st then state, state_at = tonumber(st), time end
        end
        if rest == "LEAVE -> ROAM" then
            sync(time - DAY_LENGTH)
            return
        end
        if rest:find(" %-> LEAVE$") then
            sync(time)
            return
        end
        local name = rest:match("^STATUS local=(.-)#%d+ ")
        if name then
            me = name
            -- Who has it right now, every ~2 s (catches up after joining, and after a handover).
            local has = rest:match(" owner=(.-)#%d+ ")
            if has and has ~= owner then owner, owner_at, move = has, time, nil end
            return
        end
        name = rest:match("^Ownership %-> (.+)$")
        if name or rest:find("^Taking the monster over") then
            if name and left_at and time - left_at <= HANDOVER and (not owner or left_name == owner) then
                owner, owner_at, move = nil, nil, nil -- its owner left: passed on, not hunting anyone
                return
            end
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
    local into = (now - (day_at or guess_at)) % PERIOD
    local span = night and (PERIOD - DAY_LENGTH) or DAY_LENGTH
    -- (Each "stats" line also has a plain `text`: panels before 0.1.13 don't know the style and show that.)
    local game_now = game_clock(GAME_DAWN / GAME_RATE + into, true)
    lines[#lines + 1] = { text = "Game clock " .. game_now .. ", real time " .. clock(left), style = "stats", size = 0.8,
        color = night and PERI or GOLD, chips = {
        "Game clock|" .. game_now,
        "Real time|" .. clock(left) .. "|" .. string.format("%.3f", 1 - left / span),
    } }
    -- Uncanny: on you (and what it's doing), who it's after, or what it's doing instead. Goes by its state when
    -- the sync lines are coming; without them, by an owner change this night (as before 1.13).
    local fresh = state and now - state_at < STATE_FRESH
    local on_you, on_you_doing = false, nil
    if night and fresh and state ~= 1 then
        local doing = STATES[state] or "Around"
        lines[#lines + 1] = { text = "Uncanny is " .. doing:lower(), style = "stats", size = 0.8, color = PINK, chips = { "Uncanny is|" .. doing } }
    elseif night and owner and (fresh or (owner_at and owner_at >= started - 5)) then
        local mine = owner == "you" or owner == me
        if mine then
            local doing = move and (move:sub(1, 1):upper() .. move:sub(2)) or "Hunting you"
            on_you = (fresh and now - state_at < RECENT) or (owner_at and now - owner_at < RECENT) or (move_at and now - move_at < RECENT)
            on_you_doing = doing
            lines[#lines + 1] = { text = "Uncanny is on you: " .. doing, style = "stats", size = 0.8, color = PINK, chips = { "Uncanny is on you|" .. doing } }
        else
            lines[#lines + 1] = { text = "Uncanny is after " .. owner, style = "stats", size = 0.8, color = PERI, chips = { "Uncanny is after|" .. owner } }
        end
    end
    -- A notification when it turns to you (once per hunt).
    if on_you and not on_you_since then
        on_you_since = now
        if notify and not (off_you_at and now - off_you_at < ON_YOU_AGAIN) then
            notify.post{ kind = "uncanny", tone = "problem", title = "Uncanny is on you",
                body = on_you_doing .. " \u{B7} " .. game_clock(left) .. (night and " until dawn" or ""), key = "uncanny:" .. math.floor(now) }
        end
    elseif not on_you and on_you_since then
        on_you_since, off_you_at = nil, now
    end
    -- Still guessing: let the clock be lined up with the one in the world.
    if not day_at then
        lines[#lines + 1] = { text = "Clock +15 min", style = "button", id = "later", size = 0.7 }
        lines[#lines + 1] = { text = "Clock -15 min", style = "button", id = "earlier", size = 0.7 }
    end
    hud.set(lines)
end

function on_button(id)
    -- A later clock = the day started earlier.
    if id == "later" then
        guess_at = guess_at - NUDGE
    elseif id == "earlier" then
        guess_at = guess_at + NUDGE
    end
end
