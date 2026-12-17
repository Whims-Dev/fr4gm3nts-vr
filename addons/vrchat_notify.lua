-- VRChat notifications: what happens in VRChat, in the panel's notification list (its own tab on the
-- Notifications page), and the parts worth knowing about right away popping up in front of you.
--
-- Needs the VRChat add-on, which reads VRChat's log and passes it on as events (vrchat.log, vrchat.world).
-- From VRChat's own log lines (nothing here is about one world):
--   "Received Notification: <Notification from username:Name, ... of type: requestInvite, id: ..., created at: 12/09/2026 19:59:01 UTC ..."
--                                              invites, join requests, friend requests, boops
--   "[Video Playback] Attempting to resolve URL 'https://...'"      a video player asks for a video
--   "[Video Playback] ERROR: [youtube] abc: Requested format ..."   ... and the link couldn't be turned into a video
--   "... Video player error when trying to load https://..."        a player couldn't play what it got
--   "... Started video: https://..."                                 a player says it's playing
--     Players retry by themselves (most failures are fixed within ~10 s), so a video only counts as
--     "didn't play" when 30 s after its last error it hasn't started, and no retry went quiet.
--   "[Behaviour] OnPlayerJoined Name (usr_...)" / "OnPlayerLeft"     people coming and going (one line an hour)
--   "[Behaviour] Entering Room: World"                               a new world (vrchat.world)
--   "An exception occurred during Udon execution"                    a world's script stopped
--   "Installer: Running install.exe" then "HandleApplicationQuit"    VRChat closed to update itself
--   "[Behaviour] OnDisconnected: ClientTimeout"                      lost the connection (not ...ByClientLogic: leaving on purpose)
--
-- Lines a world writes about itself are never looked at.

addon = {
    name = "VRChat notifications",
    description = "Invites, join and friend requests, videos that didn't play, VRChat closing to update, "
        .. "who came and went each hour and the worlds you visited, in the Notifications list. "
        .. "Invites, failed videos and VRChat closing pop up in front of you (each can be turned off).",
    version = "1.1",
    requires = "vrchat",
}

notify.kinds{
    { id = "invite", label = "Invites, join and friend requests", popup = true },
    { id = "video", label = "Videos that didn't play", popup = true },
    { id = "vrchat", label = "VRChat closing or losing connection", popup = true },
    { id = "boop", label = "Boops", popup = false },
    { id = "people", label = "Who came and went (each hour)", popup = false },
    { id = "world", label = "Worlds you entered", popup = false },
    { id = "script", label = "World scripts that stopped", popup = false },
}

local STALE = 120      -- seconds: a notification older than this when it arrives (VRChat re-sends them at login) is only listed
local VIDEO_WAIT = 30  -- seconds after a video's last error before it counts as not played
local RETRY_QUIET = 20 -- seconds a retry has to go without an error to count as fixed

local world = nil
local now_line = 0     -- the newest log line's time
local seen = {}        -- notification ids already handled
local videos = {}      -- url -> { attempt, error, reason, started }
local last_url = nil   -- the URL most recently asked for (resolver errors don't repeat it)
local hour = nil       -- the hour being tallied (os.time of its start) ...
local joined, left, here, peak = 0, 0, 0, 0 -- ... and its counts
local installing = 0   -- when VRChat said it's running its installer
local reports_start = false -- this world's player says when a video starts (then only that counts as played)
local script_at = {}    -- world -> when its last stopped script was posted (at most one an hour)
local stats = { tried = 0, failed = 0, invites = 0 }

-- Unix time of a UTC date (VRChat writes notification times in UTC).
local function utc(mo, d, y, h, mi, s)
    y = mo <= 2 and y - 1 or y
    local era = y // 400
    local yoe = y - era * 400
    local doy = (153 * (mo + (mo > 2 and -3 or 9)) + 2) // 5 + d - 1
    local doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
    return (era * 146097 + doe - 719468) * 86400 + h * 3600 + mi * 60 + s
end

local function in_world()
    return world and (" \u{B7} " .. world) or ""
end

-- ---- invites and friend requests
local ASKS = {
    invite        = { kind = "invite", title = "%s invited you" },
    requestInvite = { kind = "invite", title = "%s wants to join you" },
    friendRequest = { kind = "invite", title = "%s sent a friend request" },
    boop          = { kind = "boop",   title = "%s booped you" },
}

local function notified(message, time)
    local who = message:match("^Received Notification: <Notification from username:(.-), sender user id:")
    local what, id = message:match(" of type: (%a+), id: (%S+),")
    local ask = what and ASKS[what]
    if not who or not ask or seen[id] then
        return -- (group announcements and the like aren't shown)
    end
    seen[id] = true
    local mo, d, y, h, mi, s = message:match("created at: (%d+)/(%d+)/(%d+) (%d+):(%d+):(%d+) UTC")
    local made = mo and utc(tonumber(mo), tonumber(d), tonumber(y), tonumber(h), tonumber(mi), tonumber(s)) or time
    local body = nil
    local where = message:match("worldName=(.-),%s*inviteMessage") or message:match("worldName=(.-)}}")
    if what == "invite" and where and where ~= "" then
        body = "to " .. where
    elseif what == "requestInvite" and world then
        body = "you're in " .. world
    end
    stats.invites = stats.invites + (ask.kind == "invite" and 1 or 0)
    notify.post{
        kind = ask.kind, title = string.format(ask.title, who ~= "" and who or "Someone"), body = body,
        key = "ask:" .. id, time = made,
        popup = time - made < STALE, -- (re-sent at login: only listed)
    }
end

-- ---- videos
local function short(url)
    local host, path = url:match("^https?://([^/]+)(/?[^?#]*)")
    if not host then
        return url:sub(1, 80)
    end
    host = host:gsub("^www%.", "")
    local v = url:match("[?&]v=([%w_%-]+)")
    return (host .. (v and ("/watch?v=" .. v) or path)):sub(1, 80)
end

-- A plain reason from the resolver's error ("YouTube: Requested format is not available").
local function reason_of(message)
    local site, text = message:match("ERROR: %[(%w+)%] [%w_%-]+: (.+)")
    if not site then
        return nil
    end
    if text:find("not a bot", 1, true) then
        text = "wants to confirm you're not a bot"
    elseif text:find("Private video", 1, true) then
        text = "it's a private video"
    elseif text:find("Video unavailable", 1, true) then
        text = "the video isn't available"
    else
        text = text:gsub("%.%s.*$", ""):gsub("%. Use %-%-list.*$", "")
    end
    site = site == "youtube" and "YouTube" or (site:sub(1, 1):upper() .. site:sub(2))
    return site .. ": " .. text
end

local function video(url)
    local v = videos[url]
    if not v then
        v = {}
        videos[url] = v
    end
    return v
end

-- Decide about videos that failed: still not playing VIDEO_WAIT seconds after their last error.
local function settle_videos(now, live)
    for url, v in pairs(videos) do
        if v.error and now - v.error >= VIDEO_WAIT then
            local fixed = (v.started and v.started > v.error)
                or (not reports_start and v.attempt and v.attempt > v.error and now - v.attempt >= RETRY_QUIET)
            if not fixed then
                stats.failed = stats.failed + 1
                notify.post{
                    kind = "video", tone = "problem", title = "A video didn't play",
                    body = (v.reason or "the player couldn't load it") .. in_world(),
                    detail = short(url), key = "video:" .. url, time = v.error,
                    popup = live and now - v.error < VIDEO_WAIT + 15,
                }
            end
            videos[url] = nil
        elseif not v.error and v.attempt and now - v.attempt > 600 then
            videos[url] = nil -- (asked for, never heard of again: forget it)
        end
    end
end

local function video_line(message, time)
    local url = message:match("^%[Video Playback%] Attempting to resolve URL '(.-)'")
    if url then
        last_url = url
        stats.tried = stats.tried + 1
        video(url).attempt = time
        return true
    end
    if message:find("^%[Video Playback%] ERROR:") then
        if last_url then
            local v = video(last_url)
            v.error = time
            v.reason = reason_of(message) or v.reason
        end
        return true
    end
    url = message:match("[Vv]ideo player error when trying to load (%S+)")
    if url then
        local v = video(url)
        v.error = time
        return true
    end
    url = message:match("Started video: (%S+)")
    if url then
        reports_start = true
        video(url).started = time
        return true
    end
    return false
end

-- ---- people, by the hour
local hour_from, hour_to -- the hour last worked out (os.date/os.time on every line was most of this add-on's cost)
local function hour_of(time)
    if hour_from and time >= hour_from and time < hour_to then
        return hour_from
    end
    local t = os.date("*t", math.floor(time))
    t.min, t.sec = 0, 0
    hour_from = os.time(t)
    hour_to = hour_from + 3600
    return hour_from
end

local function close_hour()
    if hour and (joined > 0 or left > 0) then
        local title = joined + left == 1 and "1 person came or went" or string.format("%d joins and leaves", joined + left)
        notify.post{
            kind = "people", title = title,
            body = string.format("%d joined, %d left, up to %d here at once%s", joined, left, peak, in_world()),
            key = "people:" .. hour, time = hour + 3599,
        }
    end
    joined, left, peak = 0, 0, here
end

local function people_line(message, time)
    local h = hour_of(time)
    if hour ~= h then
        close_hour()
        hour = h
    end
    if message:find("^%[Behaviour%] OnPlayerJoined ") then
        joined = joined + 1
        here = here + 1
        peak = math.max(peak, here)
        return true
    end
    if message:find("^%[Behaviour%] OnPlayerLeft ") then
        left = left + 1
        here = math.max(0, here - 1)
        return true
    end
    return false
end

-- ---- everything else
local function handle_log(message, time)
    now_line = math.max(now_line, time)
    settle_videos(now_line, not fvr.replaying)
    if message:sub(1, 21) == "Received Notification" then
        notified(message, time)
        return
    end
    if video_line(message, time) or people_line(message, time) then
        return
    end
    if message:find("Installer: Running install.exe", 1, true) then
        installing = time
    elseif message:find("HandleApplicationQuit", 1, true) then
        local updating = time - installing < 30
        notify.post{
            kind = "vrchat", tone = updating and "info" or "problem",
            title = updating and "VRChat closed to update itself" or "VRChat closed",
            body = updating and "Start it again to get the new version" or nil,
            key = "quit:" .. math.floor(time), time = time,
        }
        here = 0
    elseif message:find("^%[Behaviour%] OnDisconnected: ") and not message:find("ByClientLogic", 1, true) then
        -- (DisconnectByClientLogic is VRChat leaving a world on purpose; timeouts and the like are real)
        local why = message:match("OnDisconnected: (%w+)") or ""
        notify.post{ kind = "vrchat", tone = "problem", title = "VRChat lost its connection", body = why:gsub("(%l)(%u)", "%1 %2"):lower() .. in_world(), key = "lost:" .. math.floor(time), time = time }
    elseif message:find("An exception occurred during Udon execution", 1, true) and time - (script_at[world or "?"] or 0) > 3600 then
        script_at[world or "?"] = time
        notify.post{
            kind = "script", tone = "problem", title = "A world script stopped",
            body = "The world's problem, not yours: rejoin to reset it" .. in_world(),
            key = "script:" .. (world or "?"), time = time,
        }
    end
end

local function handle_world(name, time)
    world = name
    here = 0
    videos = {}
    reports_start = false
    notify.post{ kind = "world", title = "You entered " .. name, key = "world:" .. name .. ":" .. math.floor(time), time = time }
end

local function summary()
    local lines = {}
    if world then
        lines[#lines + 1] = { text = "In " .. world, style = "label" }
        lines[#lines + 1] = { text = string.format("%d here now", here), size = 0.9 }
    end
    lines[#lines + 1] = { text = "Today", style = "label" }
    lines[#lines + 1] = { text = string.format("%d videos asked for, %d didn't play", stats.tried, stats.failed), size = 0.8 }
    lines[#lines + 1] = { text = string.format("%d invites and requests", stats.invites), size = 0.8 }
    notify.summary(lines)
end

events.on("vrchat.world", function(e) handle_world(e.name, e.time) end)
events.on("vrchat.log", function(e) handle_log(e.message, e.time) end)

local shown = ""
local since = 0
function on_update(dt)
    since = since + dt
    if since < 1 then
        return
    end
    since = 0
    if not fvr.replaying then
        settle_videos(math.max(now_line, fvr.time()), true)
    end
    local s = string.format("%s|%d|%d|%d|%d", world or "", here, stats.tried, stats.failed, stats.invites)
    if s ~= shown then
        shown = s
        summary()
    end
end
