-- ReactiveSlashCo: your own song, in stems, building up as your health drops in SlashCo.
--
--   Scathed  (5-6 health)   drums + bass
--   Hurt     (3-4)          + other
--   Critical (1-2)          + vocals (the whole song)
--   Scathed or worse while the helicopter is on its way: the whole song too
--   7 health or more, dead, escaped, or not in a round: silence
--
-- You bring the stems: one sound file each for drums, bass, other and vocals (what stem splitters
-- make), in a folder you pick in this add-on's settings. Only you hear them.
--
-- Boosts: when you use a Balkan Boost or Rascal Rage the stems go quiet until it's over. With a boost song
-- picked, that song plays from the moment you use it: it climbs to a third of its volume during the windup, goes
-- to full when the boost starts and fades out over the last 5 seconds (the boost's or its own, whichever comes
-- first). VRChat fades out over the windup and stays muted while the boost's own song is loud.
-- (All of VRChat, voices too: its world slider can't be moved from outside.) SlashCo logs only the use
-- ("... Balkan Boost with reason: ItemUse"), so the rest is timed: both items' songs hit full volume at
-- 0:32 and the effects end at 2:41.7. Lining the song up with that is up to whoever makes the file: the
-- Guide button beside Boost song has the times.
--
-- Escaping isn't logged as such, but boarding the helicopter makes you immobile, and that is.
--
-- Needs the VRChat add-on. SlashCo logs your health whenever it changes ("Current user health: 5");
-- you start each round with 10. See slashco.lua for the other lines.

if not stems or not song or not fvr.duck_app then
    error("ReactiveSlashCo needs a newer FragmentsVR: update it from the Overview page", 0)
end

addon = {
    name = "ReactiveSlashCo",
    description = "Plays your own song in SlashCo, building up as your health drops: drums and bass when you're Scathed, "
        .. "the other instruments when Hurt, and the vocals when Critical, or when Scathed or worse during the escape. "
        .. "Pick a folder with the song's stems (Drums, Bass, Other, Vocals) in Settings. Only you hear it. "
        .. "Can also play your own song over a Balkan Boost or Rascal Rage.",
    version = "1.4",
    requires = "vrchat",
}

local PREVIEW_FOR = 20 -- seconds
local RISE, CALM, CUT = 1.0, 1.5, 0.4 -- fades: more stems, fewer (or healed), dead / round over

local BOOSTS = { ["Balkan Boost"] = true, ["Rascal Rage"] = true }
-- Seconds after use: VRChat faded out (from the use on), your song at full volume, the effects' end.
local BOOST_LOUD, BOOST_DROP, BOOST_OVER = 31.8, 32.0, 161.7
local WINDUP_LEVEL, DROP_RISE, BOOST_FADE = 1 / 3, 0.1, 5 -- the song's level at the windup's end; fades
local LOG_LAG = 0.2 -- the log line reaches us about this late
local DUCK_STEP = 1 -- seconds between VRChat's volume steps during the windup

local ORDER = { "drums", "bass", "other", "vocals" }
local NAMES = { drums = "Drums", bass = "Bass", other = "Other", vocals = "Vocals" }
local WORDS = { drums = "drum", bass = "bass", other = "other", vocals = "vocal" } -- in the file names
-- How many of ORDER play.
local LEVELS = { scathed = 2, hurt = 3, critical = 4 }

settings.define({
    { id = "song", kind = "folder", label = "Song",
        detail = "The folder with the song's stems: one file each, with Drums, Bass, Other and Vocals in their names." },
    { id = "volume", label = "Volume", default = 0.5,
        options = { { "10%", 0.1 }, { "20%", 0.2 }, { "35%", 0.35 }, { "50%", 0.5 }, { "75%", 0.75 }, { "100%", 1 } } },
    { id = "try", kind = "buttons", label = "Try it", detail = "Plays that mix for " .. PREVIEW_FOR .. " seconds.",
        options = { { "Scathed", "scathed" }, { "Hurt", "hurt" }, { "Critical", "critical" }, { "Stop", "stop" } } },
    { id = "boost_on", label = "Your song during boosts", default = true,
        detail = "When you use a Balkan Boost or Rascal Rage: plays the song below, fades VRChat out over the windup "
            .. "and keeps it muted, voices too, while the boost's own is loud (0:32 to 2:42)." },
    { id = "boost_song", kind = "file", label = "Boost song",
        detail = "You line the file up with the boost yourself. The guide has the times.",
        guide = {
            { "0:00", "You use the item, and your file starts. It fades in slowly, up to a third of your volume, "
                .. "while VRChat fades out." },
            { "0:32", "Put your drop here. Your song goes to full volume. VRChat is silent by now." },
            { "2:37", "Your song fades out over 5 seconds. A shorter file does that at its own end." },
            { "2:42", "The boost is over and VRChat is back." },
            { "Drop too late?", "Cut the start of the file. A drop at 0:50 needs the first 18 seconds gone." },
            { "Drop too early?", "Add silence at the start. A drop at 0:12 needs 20 seconds of it." },
            { "Check it", "Press Drop below. It starts at 0:27, so your drop should hit 5 seconds later." },
        } },
    { id = "boost_volume", label = "Boost song volume", default = 0.5,
        options = { { "10%", 0.1 }, { "20%", 0.2 }, { "35%", 0.35 }, { "50%", 0.5 }, { "75%", 0.75 }, { "100%", 1 } } },
    { id = "boost_try", kind = "buttons", label = "Try the boost song", detail = "The start, just before the drop, or the ending.",
        options = { { "Start", 0 }, { "Drop", 27 }, { "Ending", 152 }, { "Stop", -1 } } },
})

local in_slashco, in_round = false, false
local health, dead, escaping = 10, false, false
local landing, escaped = false, false -- the helicopter's coming down; you're on it
local new_round = false -- the song starts over
local preview, preview_until = nil, 0
local boost_at = nil -- when you used the boost that's on (the latest one)
local boost_ready = false -- there's a boost song that opens
local song_over = BOOST_OVER -- when it has faded out: with the boost, or at the file's end if that's sooner
local song_stage = nil -- "windup", "full" or "ending": the fade it was last given
local song_for = nil -- the boost (its boost_at) the song is playing for
local muted_for = nil -- ...and the one VRChat is turned down for
local muted_level, muted_next = 1, 0 -- how far down it was last sent, and when the next step is due
local song_settled = 0 -- started partway in: the next fade waits until it's up to its level
local song_try = nil -- the "Try the boost song" buttons: plays until then...
local try_zero = 0 -- ...as if the boost was used at this time
local last = 0 -- how many stems play now

local function load_song()
    local found = stems.load("song", WORDS)
    if settings.get("song") == "" then
        settings.note("song", "")
        return
    end
    local have, missing = {}, {}
    for _, id in ipairs(ORDER) do
        local list = found[id] and have or missing
        list[#list + 1] = NAMES[id]
    end
    if #have == 0 then
        settings.note("song", "No stems found in this folder", "problem")
    elseif #missing > 0 then
        settings.note("song", "Not found: " .. table.concat(missing, ", "), "problem")
    else
        settings.note("song", "Found " .. table.concat(have, ", "))
    end
end

local function load_boost_song()
    local length = song.load("boost_song")
    boost_ready = length ~= nil
    song_over = math.min(length or BOOST_OVER, BOOST_OVER)
    if settings.get("boost_song") == "" then
        settings.note("boost_song", "")
    elseif not length then
        settings.note("boost_song", "This file can't be opened", "problem")
    elseif length < BOOST_OVER - BOOST_FADE then
        settings.note("boost_song", fvr.format_duration(length) .. " long: it ends before the boost does", "problem")
    else
        settings.note("boost_song", fvr.format_duration(length) .. " long")
    end
end

local function playing() -- in a round, alive and not away yet
    return in_round and not dead and not escaped
end

local function round_level()
    if not playing() or boost_at or health <= 0 or health > 6 then
        return 0
    end
    if escaping or health <= 2 then
        return LEVELS.critical
    end
    return health <= 4 and LEVELS.hurt or LEVELS.scathed
end

local function apply()
    local level = 0
    if song_try then
        preview = nil
    elseif preview and fvr.time() < preview_until then
        level = LEVELS[preview]
    else
        preview = nil
        level = round_level()
        -- (VRChat can close or crash without a word in its log.)
        if level > 0 and not fvr.process_running("VRChat.exe") then
            level = 0
        end
    end
    local volume = settings.get("volume")
    local mix = {}
    for i = 1, level do
        mix[ORDER[i]] = volume
    end
    local fade = level >= last and RISE or CALM
    if level == 0 and (boost_at or not playing()) then
        fade = CUT
    end
    stems.mix(mix, fade)
    last = level
end

local function leave_round()
    in_round, dead, escaping, health = false, false, false, 10
    landing, escaped = false, false
    boost_at = nil
end

-- The song's volume `at` seconds into the boost: climbing, full, or fading out. Each fade is handed over once.
local function follow_song(at, start)
    local full = settings.get("boost_volume")
    local stage, level, seconds = "full", full, DROP_RISE
    if at >= song_over - BOOST_FADE then
        stage, level, seconds = "ending", 0, song_over - at
    elseif at < BOOST_DROP - DROP_RISE then
        stage, level, seconds = "windup", full * WINDUP_LEVEL, BOOST_DROP - DROP_RISE - at
    end
    if start and stage == "windup" and at >= 1 then
        -- Into the middle of the climb: to where it would be by now, the rest of the climb comes next.
        song.play(level * at / BOOST_DROP, at, 0.1)
        song_stage, song_settled = nil, at + 0.2
    elseif start then
        song.play(stage == "ending" and full or level, at, stage == "windup" and seconds or 0.1)
        song_stage, song_settled = stage ~= "ending" and stage or nil, at + 0.2
    elseif stage ~= song_stage and at >= song_settled then
        song.volume(level, seconds)
        song_stage = stage
    end
end

-- The boost that's on: its song, and VRChat muted while the boost's own is loud.
local function boost()
    local now = fvr.time()
    if boost_at and (now - boost_at >= BOOST_OVER or not playing() or not fvr.process_running("VRChat.exe")) then
        boost_at = nil
    end
    local at = boost_at and now - boost_at
    local on = at ~= nil and boost_ready and settings.get("boost_on")

    if on and at < song_over then
        local start = song_for ~= boost_at
        song_for, song_try = boost_at, nil
        follow_song(at, start)
    elseif song_for then
        song_for = nil
        song.volume(0, CUT)
    elseif song_try and now >= song_try then
        song_try = nil
        song.volume(0, CALM)
    elseif song_try then
        follow_song(now - try_zero)
    end

    -- VRChat fades out over the windup, a step a second (the panel's fades are short), silent by BOOST_LOUD.
    if on then
        if muted_for ~= boost_at or (muted_level > 0 and now >= muted_next) then
            local reach = math.min(at + DUCK_STEP, BOOST_LOUD)
            local level = math.max(0, 1 - reach / BOOST_LOUD)
            if at >= BOOST_LOUD then
                level = 0
            end
            -- (comes back by itself when the boost is over)
            fvr.duck_app("VRChat.exe", level, BOOST_OVER - at, math.max(0.2, reach - at))
            muted_for, muted_level, muted_next = boost_at, level, now + DUCK_STEP
        end
    elseif muted_for then
        muted_for = nil
        fvr.restore_app("VRChat.exe", 0.4)
    end
end

events.on("vrchat.world", function(e)
    in_slashco = e.name:find("SlashCo", 1, true) ~= nil
    leave_round()
end)

events.on("vrchat.log", function(e)
    local m = e.message
    if m:find("HandleApplicationQuit", 1, true) then
        in_slashco = false
        leave_round()
        return
    end
    if not in_slashco then
        return
    end
    if m == "SLASHCO Game setup." then
        leave_round()
        in_round, new_round = true, true
    elseif m == "SLASHCO Client STOP GAME" then
        leave_round()
    elseif m == "Player Deathed." then
        dead = true
    elseif m:find("^Helicopter escape processing") then
        escaping = true
    elseif m:find("^Forcing Helicopter to land") then
        landing = in_round
    elseif landing and m:find("Immobile status changed to: True", 1, true) then
        escaped = true
    elseif m:find("^Calling to Hibernate .* with reason: ItemUse") then
        if playing() and BOOSTS[m:match("current ItemType: (.-) with reason")] then
            -- (the log's time is in whole seconds: live, now is closer)
            local now = fvr.time()
            boost_at = not fvr.replaying and math.abs(now - e.time) < 3 and now - LOG_LAG or e.time
        end
    else
        local hp = m:match("^Current user health: (%d+)")
        if hp then
            health = tonumber(hp)
        end
    end
end)

function on_setting(id, value)
    if id == "song" then
        load_song()
    elseif id == "try" then
        preview = LEVELS[value] and value or nil
        preview_until = fvr.time() + PREVIEW_FOR
        if song_try then
            song_try = nil
            song.volume(0, CUT)
        end
    elseif id == "boost_song" then
        song_for, song_try = nil, nil
        load_boost_song()
    elseif id == "boost_volume" then
        song_stage = nil -- (the fade it's in is given again, to the new volume)
    elseif id == "boost_try" and not song_for then
        if value >= 0 and boost_ready then
            local from = math.max(0, math.min(value, song_over - 10)) -- (a short file's ending comes sooner)
            local now = fvr.time()
            try_zero = now - from
            song_try = now + math.min(PREVIEW_FOR, song_over - from)
            follow_song(from, true)
        elseif song_try then
            song_try = nil
            song.volume(0, CUT)
        end
    end
    apply()
end

-- (Not called while catching up on an old log, so nothing plays from that.)
function on_update()
    if new_round then
        new_round = false
        if last == 0 then
            stems.restart()
        end
    end
    boost()
    apply()
end

load_song()
load_boost_song()
