# FragmentsVR add-ons

Add-ons are small [Lua 5.4](https://www.lua.org/manual/5.4/) scripts that show a few lines
on your **left wrist**, like a watch. They aren't tied to one game: an add-on can read a
game's log itself and share what it finds with other add-ons (the VRChat add-on does this
for VRChat, and SlashCo builds on it, see "Add-ons that talk to each other" below). Every
`.lua` file in this folder (`Documents\FragmentsVR\Add-ons`) is one add-on.

- Save a file and it reloads right away: no restart needed.
- Turn add-ons on and off on the **Add-ons** page of the FragmentsVR panel (SteamVR
  dashboard). It also shows each add-on's errors.
- Add-ons can't read or write files (except following a log with `logs.follow`, and playing sound files you pick with `stems.load` and `song.load`; read-only), start programs (except Steam apps, see `fvr.launch_steam`) or use the network (except `osc.copy`: this PC and the home network only), and any single
  call that runs longer than 250 ms is stopped.

`vrchat.lua` (reads VRChat's log, publishes it as events), `slashco.lua` (round timer + special items for SlashCo, listens to those events) `reactive_slashco.lua` (a song in stems that follows your health in SlashCo) and `slimevr.lua` (a watch button that starts SlimeVR) are complete examples.

## An add-on

```lua
addon = {
    name = "World clock",
    description = "How long you've been in the current world.",
    version = "1.0",
    requires = "vrchat", -- needs the VRChat add-on (see below)
}

local entered = nil

events.on("vrchat.world", function(e)
    entered = e.time
end)

function on_update(dt)
    if entered then
        hud.set({
            { text = "IN THIS WORLD", size = 0.8, color = "#9AA3B5" },
            { text = fvr.format_duration(fvr.time() - entered), size = 2 },
        })
    end
end
```

## Things you can define

All optional.

| Function | Called |
|---|---|
| `on_load()` | Once, after the file has run. |
| `on_update(dt)` | About 10 times a second. `dt` = seconds since the last call. |
| `on_button(id)` | One of your buttons (style `"button"`, below) was pressed: pointed at with the other controller and the trigger pulled. `id` is the button's `id`. |
| `on_panel_closed(id)` | The user closed one of your panels (its × button), or a newer panel pushed it out. `id` is the panel's id (`""` if it has none). |
| `on_log_line(id, line)` | Only if you follow a log with `logs.follow`: a raw line of that log (see below). |
| `on_log_file(id, name)` | Only with `logs.follow`: the followed log is now this file (a new game session started). |

## Add-ons that talk to each other

Reading a game's log and understanding it is one job; showing something on the wrist from it
is another. So an add-on can be a **provider**: it follows a log, makes sense of the lines
and publishes **events**. Other add-ons listen. Nothing in FragmentsVR itself knows about
VRChat or any other game: the VRChat add-on is just an add-on.

**Providing** (this is what `vrchat.lua` does):

```lua
addon = { name = "VRChat", version = "2.0", provides = "vrchat" }

logs.follow{ id = "vrchat", root = "locallow", dir = "VRChat/VRChat", pattern = "output_log_*.txt" }

function on_log_line(source, line)
    -- ...work out what the line means...
    events.emit("vrchat.log", { message = "...", time = 1700000000, level = "Debug" })
end
```

- `logs.follow{ id, label, root, dir, pattern }` follows the newest file in a folder that
  matches `pattern` (`*` is a wildcard; it must end in `.txt` or `.log`). `root` is one of
  `locallow`, `localappdata`, `appdata` or `documents`; `dir` is a folder below it
  (`/` separators, no `..`). Read-only, up to 4 logs per add-on. The file's current contents
  arrive first (with `fvr.replaying` set), then new lines as they're written. A long log takes
  a few seconds to catch up on: it's fed a little each frame so the panel never freezes, your
  `on_update` isn't called and your wrist lines aren't shown until it has caught up.
- `events.emit(topic, fields)` publishes an event. `topic` looks like `vrchat.world`: the part
  before the first dot is a **namespace**, which your add-on must list in `provides` (a
  string or a list). `fields` is a flat table of strings, numbers and booleans.

**Listening** (this is what `slashco.lua` does):

```lua
addon = { name = "SlashCo", version = "2.0", requires = "vrchat" }

events.on("vrchat.log", function(e)
    -- e.message, e.time, e.level
end)
```

- `events.on(topic, fn)` calls `fn(event)` with the event's fields in a table. Call it while the
  add-on loads (at the top of the file or in `on_load`).
- An add-on that loads later (you turn it on, save the file, or start FragmentsVR in the
  middle of a game) first gets the events published so far, in order, with `fvr.replaying`
  set to `true`. So it knows what happened before, exactly like a log replay. Use the `time`
  in the event rather than `fvr.time()` when reacting to it. In a very long session only the
  newest ones are kept (about 24 MB, roughly the last couple of hours of a busy VRChat log),
  plus the newest event of each topic however old (so the world you're in is never lost).
- `requires = "vrchat"` says which providers it needs. If nothing provides a namespace you
  use (the provider is turned off or missing), your add-on stops and its card says it is
  waiting; it starts again, with everything replayed, when the provider is back. If the
  provider reloads, add-ons listening to it reload too, so nobody keeps stale state.

The events the **VRChat add-on** publishes:

| Topic | Fields |
|---|---|
| `vrchat.log` | `message` (the line's text after the timestamp and level), `time` (Unix seconds), `level` (`"Debug"`, `"Warning"`, `"Error"`, or `""` for the extra lines of a multi-line entry). |
| `vrchat.world` | `name` (as VRChat logs it, e.g. `"SlashCo VR"`), `time`. Published just before the same moment's `vrchat.log` line. |

The same recipe works for any game that writes a log: write a provider for it, and add-ons for that game
listen to its events.

> Older add-ons defined `on_vrchat_log(message, time, level)` and `on_world(name, time)`. Those are no
> longer called (an add-on that still has them shows a note on its card). Move the bodies into
> `events.on("vrchat.log", ...)` and `events.on("vrchat.world", ...)` and add `requires = "vrchat"`.

## Things you can call

| Call | Does |
|---|---|
| `hud.set(lines)` | Shows `lines` on the wrist (replacing what this add-on showed before). Each line is a string, or a table: `{ text = "7:42", size = 2.4, color = "#5CE0EB" }`. `size` is 0.5 to 3 (1 = normal), `color` is `"#RRGGBB"` or `0xRRGGBB`. Up to 12 lines. |
| `hud.set` styles | Add `style = ...` to a line for something fancier than plain text (big lines, `size` 1.5 and up, are drawn bold with a soft glow): |
| `"label"` | Small spaced-out capitals between two short rules: a heading. `{ text = "SlashCo round", size = 0.75, style = "label" }` |
| `"badge"` | A tinted pill with a dot, for events. `{ text = "Helicopter called", size = 0.8, style = "badge", color = "#5CE0EB" }` |
| `"chips"` | A row of outlined pills from a list, wrapping as needed. `{ style = "chips", chips = { "The Rock", "The Baby ×2" }, size = 0.7, color = "#F5BE4F" }` |
| `"meter"` | The text, then a bar of `max` segments with `value` of them lit. `change` (e.g. `2` or `-3`) highlights the ones just gained or lost. `{ text = "Health 8", style = "meter", value = 8, max = 10, change = -2, color = "#6BE38A" }` |
| `"stats"` | Side-by-side tiles (up to 4), one per entry in `chips` written `"Label|value|fraction"`: small capitals over a bold value, and with a fraction (0 to 1) a slim bar along the bottom. For secondary timers. `{ style = "stats", chips = { "Game clock|13:40", "Real time|7:03|0.42" }, color = "#8F9BFF" }` |
| `"button"` | A pill you press: point at it with the other controller and pull the trigger, and your `on_button(id)` runs. `{ text = "People", style = "button", id = "people", size = 0.7 }` |
| `"item"` | A list row: an `icon` dot (`"+"` green, `"-"` red, or a short symbol), the text, and `right` at the far end. `{ text = "Sprinki", style = "item", icon = "+", right = "2m", size = 0.8 }` |
| `hud.clear()` | Removes this add-on's lines. The wrist display hides when no add-on shows anything. |
| `panel.show(title, lines [, id])` | Opens one of your panels (or updates it): a card just above the watch with `title` in its header and `lines` (same format and styles as `hud.set`, up to 60) in it. When they don't all fit, point at the panel and push the stick to scroll. Like the watch's performance card, it can be popped out into the room, dragged with grip, pushed / pulled with the stick and resized with both grips. Give panels different `id` strings to have several open at once (e.g. `"people"` and `"alerts"`); up to 3 panels are open at once across all add-ons, and opening another closes the oldest. |
| `panel.hide([id])` | Closes that panel. |
| `panel.is_open([id])` | `true` while that panel is open (the user can close it too: see `on_panel_closed`). |
| `watch.buttons(list)` | Your buttons on the watch (up to 6 for each add-on). Call it again to change them live. Each: `{ id = "osc", icon = "OSC", name = "OSC", info = "268 sent", color = "#FF7A59", dim = false, active = false, enabled = true, more = false }`. They go in the watch's dock while it has room (7 favorites, which the user picks), and always on the Buttons card behind the dots. `icon` is up to 3 characters, or `"@slimevr"` for SlimeVR's face. `name` is shown when pointed at and on its tile (without one: your add-on's name), `info` is the live line under it (without one: "On" while `active`, "Off" while `dim`). `color` is its own color (without one it gets one). `active` fills it in; `dim` grays it out but it can still be pressed; `enabled = false` grays it out and it can't be pressed. `more = true` keeps it behind the dots until the user makes it a favorite: for buttons that are rarely needed. Pressing one calls `on_button(id)`. `watch.buttons({})` removes them. |
| `fvr.process_running(exe)` | `true` if a program with that exe name (e.g. `"SlimeVR.exe"`, any case) is running. Checked at most every 2 s. |
| `fvr.launch_steam(appid)` | Starts one of your Steam apps (`steam://rungameid/<appid>`); returns `true` if Steam was asked to. Once every 3 s at most, never while replaying. |
| `fvr.duck_app(exe, volume, seconds [, fade])` | Turns a running program down in Windows' volume mixer: `volume` 0 is silent, 1 is how it was. It comes back by itself after `seconds` (600 at most), and also when your add-on stops or the panel closes. If the user moves the slider meanwhile, theirs stays. `fade` is in seconds (default 0.3). |
| `fvr.restore_app(exe [, fade])` | Brings it back now. |
| `fvr.time()` | Now, in Unix seconds (with fractions). |
| `fvr.devices()` | SteamVR's connected headset, controllers and trackers, each `{ kind = "tracker", role = "left_foot", model = "SlimeVR Tracker", id = "human://LEFT_FOOT", battery = 0.08, charging = false, tracking = true }`. `kind` is `headset`, `controller` or `tracker`; `role` is `left` / `right` for controllers, and `hips`, `chest`, `left_foot`, `left_knee`, `left_elbow`, `left_shoulder` (and the `right_` ones) for trackers, or `nil` when unknown (SlimeVR's thigh trackers are knees, ankles are feet). `battery` is 0 to 1, `nil` if it doesn't report one. `id` is its serial: use it to tell devices apart. `tracking` is `false` while it has lost tracking. Read at most every 2 s; empty outside VR. Example, a low battery warning once per device: `for _, d in ipairs(fvr.devices()) do if d.battery and d.battery < 0.15 and not d.charging and not warned[d.id] then warned[d.id] = true; notify.post{ kind = "battery", title = (d.role or d.kind) .. " at " .. math.floor(d.battery * 100) .. "%" } end end` |
| `fvr.format_duration(seconds)` | `"7:42"` or `"1:02:03"`. |
| `fvr.replaying` | `true` while old log lines or events are being replayed to you (see above). |
| `fvr.log(...)` | Writes to the panel's log file (`fvr_settings.log`), for debugging. |
| `notify.kinds(list)` | Declares the kinds of notification this add-on posts (up to 12), each with its own "pop up" switch on the panel's Notifications page: `{ { id = "invite", label = "Invites", popup = true }, ... }`. `popup` is the default; the user's choice wins. Call it once, at the top. |
| `notify.post(n)` | Puts a notification in the panel's list (and the add-on gets its own tab there). `n = { kind = "invite", title = "Sam invited you", body = "to Movie & Chill", detail = "small grey line", key = "invite:abc", tone = "problem", time = 1796848545, popup = false }`. Only `title` is needed. Posts with the same `key` merge into one (×2, ×3...). `tone = "problem"` tints it red. `time` is when it happened (default now). `popup = false` keeps this one in the list only. Its kind's switch decides whether it pops up in front of you; replayed posts never pop up. Up to 30 a minute. Returns `true` if it was taken. |
| `notify.summary(lines)` | What this add-on says about now, shown above its kind switches on its tab (same lines as `hud.set`, up to 20). |
| `notify.busy(reason)` | Says the user is in the middle of something (a chase, a round): new pop-ups wait (still listed) until `notify.busy(nil)`, unless the user turned "Wait while I'm busy" off. |
| `settings.define(list)` | This add-on's settings, shown under its row on the Add-ons page (its **Settings** button) and kept between sessions. Each: `{ id = "tracker", label = "Full body trackers", detail = "small line under it", default = 15, options = { { "Off", 0 }, { "15%", 15 }, { "30%", 30 } } }`. A `true` / `false` default makes a switch (no options); otherwise it's a row of up to 8 choices, each `{ label, value }` (or a plain string, its own label and value). Up to 16 settings. Call it at the top of the script. |
| `settings.get(id)` | That setting's value now (what the user picked, else the default). When the user changes one, `on_setting(id, value)` runs if you define it. |
| `settings.define` kinds | Two more kinds of setting. `kind = "folder"`: a **Choose folder** button that opens the Files card; `settings.get` gives the picked folder's name (`""` = none), not where it is, and `on_setting(id, name)` runs when one is picked. `kind = "buttons"`: its `options` are buttons, and pressing one runs `on_setting(id, value)` (nothing is kept). Neither has a `default`. |
| `settings.note(id, text [, "problem"])` | Puts a line under that setting, like `"Found Drums, Bass"` (`"problem"` tints it as a warning; `""` removes it). |
| `stems.load(id, words)` | Loads a song split into stems (one sound file each: wav, mp3, flac, m4a, aac or wma) from the folder picked for your `kind = "folder"` setting `id`. `words` says which file is which: `{ drums = "drum", bass = "bass" }` takes the file whose name has that word nearest its end. Up to 8. Returns the ones found: `{ drums = true }`. The song starts silent. |
| `stems.mix(volumes [, seconds])` | Each stem's volume, 0 to 1, e.g. `{ drums = 0.5, bass = 0.5 }`; ones you leave out go silent. Fades there over that many seconds (default 1). The stems always stay in step and the song loops. While all are silent it waits where it is. Plays on the PC's default output, so only the user hears it. |
| `stems.restart()` | Takes the song back to its beginning. |
| `kind = "file"` | A setting like `kind = "folder"`, but the user picks one sound file (a **Choose file** button). Both kinds can have `guide = { { "0:32", "Put the drop here" }, ... }` (up to 12 rows): a **Guide** button beside the other one opens those rows under the setting. |
| `song.load(id)` | Loads the sound file picked for your `kind = "file"` setting `id`. Returns its length in seconds, or `nil` if none is picked or it can't be opened. It's apart from `stems.*`: both can play. |
| `song.play(volume [, from [, fade]])` | Plays it once, at `volume` (0 to 1), from `from` seconds in (default 0), faded in over `fade` seconds (default 0.1). Only the user hears it. |
| `song.volume(volume [, fade])` | Changes its volume while it plays (fade default 0.3 s); 0 stops it. |
| `osc.copy{ from, path, to }` | Sends the values one app shares over OSCQuery to another app, once. `from` is the first app's OSCQuery port on this PC, `path` the part to send (`"/avatar"`), `to` the other app's OSCQuery address (`"192.168.1.20:9001"`, on this PC or the home network). Returns `false` if one is still running. When it's done, `on_osc_copied(sent, error)` runs: how many values were sent, and what went wrong (`nil` if nothing did). |
| `addon.notifications = "general"` | (In the `addon` table.) Its notifications go in the general list, without a tab of its own on the Notifications page, and its bell shows on the Add-ons page from the start. For add-ons with only a few kinds of notification, like Battery. |

Also available: Lua's `string`, `table`, `math`, `utf8` and `coroutine` libraries, and
`os.time`, `os.clock`, `os.date` and `os.difftime`.

## Finding log lines to react to

VRChat's log is in `%USERPROFILE%\AppData\LocalLow\VRChat\VRChat\output_log_*.txt`
(newest file = current session). Worlds made with Udon often write their own events there,
like SlashCo's `SLASHCO Game setup.`. Search the file for words you expect and match the
exact text in your `vrchat.log` listener.

Please respect worlds that hide information on purpose: don't make add-ons that reveal
things the game keeps secret from players.
