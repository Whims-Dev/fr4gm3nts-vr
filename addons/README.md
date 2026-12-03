# FragmentsVR add-ons

Add-ons are small [Lua 5.4](https://www.lua.org/manual/5.4/) scripts that react to what
happens in VRChat and show a few lines on your **left wrist**, like a watch. Every `.lua`
file in this folder (`Documents\FragmentsVR\Add-ons`) is one add-on.

- Save a file and it reloads right away: no restart needed.
- Turn add-ons on and off on the **Add-ons** page of the FragmentsVR panel (SteamVR
  dashboard). It also shows each add-on's errors.
- Add-ons can't read or write files, start programs or use the network, and any single
  call that runs longer than 250 ms is stopped.

`slashco.lua` (round timer + special items for SlashCo) is a complete example.

## An add-on

```lua
addon = {
    name = "World clock",
    description = "How long you've been in the current world.",
    version = "1.0",
}

local entered = nil

function on_world(name, time)
    entered = time
end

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

All optional. `time` is the log line's timestamp in Unix seconds.

| Function | Called |
|---|---|
| `on_load()` | Once, after the file has run. |
| `on_vrchat_log(message, time, level)` | For every line VRChat writes to its log. `message` is the text after the timestamp and level (`level` is e.g. `"Debug"`, `"Warning"`, `"Error"`, or `""` for the extra lines of a multi-line entry). |
| `on_world(name, time)` | When you enter a world (`name` as VRChat logs it, e.g. `"SlashCo VR"`). Also arrives as a log line. |
| `on_update(dt)` | About 10 times a second. `dt` = seconds since the last call. |
| `on_button(id)` | One of your buttons (style `"button"`, below) was pressed: pointed at with the other controller and the trigger pulled. `id` is the button's `id`. |
| `on_panel_closed()` | The user closed your panel (its × button). |

When an add-on loads (FragmentsVR starts, you save the file, or you turn it on), everything
already in VRChat's current log is replayed to it first, with `fvr.replaying` set to
`true`. That way an add-on loaded halfway through a game still knows what happened
before. Use the `time` you're given rather than `fvr.time()` when reacting to log lines.

## Things you can call

| Call | Does |
|---|---|
| `hud.set(lines)` | Shows `lines` on the wrist (replacing what this add-on showed before). Each line is a string, or a table: `{ text = "7:42", size = 2.4, color = "#5CE0EB" }`. `size` is 0.5 to 3 (1 = normal), `color` is `"#RRGGBB"` or `0xRRGGBB`. Up to 12 lines. |
| `hud.set` styles | Add `style = ...` to a line for something fancier than plain text (big lines, `size` 1.5 and up, are drawn bold with a soft glow): |
| `"label"` | Small spaced-out capitals between two short rules: a heading. `{ text = "SlashCo round", size = 0.75, style = "label" }` |
| `"badge"` | A tinted pill with a dot, for events. `{ text = "Helicopter called", size = 0.8, style = "badge", color = "#5CE0EB" }` |
| `"chips"` | A row of outlined pills from a list, wrapping as needed. `{ style = "chips", chips = { "The Rock", "The Baby ×2" }, size = 0.7, color = "#F5BE4F" }` |
| `"meter"` | The text, then a bar of `max` segments with `value` of them lit. `change` (e.g. `2` or `-3`) highlights the ones just gained or lost. `{ text = "Health 8", style = "meter", value = 8, max = 10, change = -2, color = "#6BE38A" }` |
| `"button"` | A pill you press: point at it with the other controller and pull the trigger, and your `on_button(id)` runs. `{ text = "People", style = "button", id = "people", size = 0.7 }` |
| `"item"` | A list row: an `icon` dot (`"+"` green, `"-"` red, or a short symbol), the text, and `right` at the far end. `{ text = "Sprinki", style = "item", icon = "+", right = "2m", size = 0.8 }` |
| `hud.clear()` | Removes this add-on's lines. The wrist display hides when no add-on shows anything. |
| `panel.show(title, lines)` | Opens your own panel (or updates it): a card just above the watch with `title` in its header and `lines` (same format and styles as `hud.set`, up to 16) in it. Like the watch's performance card, it can be popped out into the room, dragged with grip, pushed / pulled with the stick and resized with both grips. One add-on panel shows at a time: the most recently opened. |
| `panel.hide()` | Closes your panel. |
| `panel.is_open()` | `true` while your panel is open (the user can close it too: see `on_panel_closed`). |
| `fvr.time()` | Now, in Unix seconds (with fractions). |
| `fvr.format_duration(seconds)` | `"7:42"` or `"1:02:03"`. |
| `fvr.world()` | The current world's name. |
| `fvr.replaying` | `true` while the log is being replayed (see above). |
| `fvr.log(...)` | Writes to the panel's log file (`fvr_settings.log`), for debugging. |

Also available: Lua's `string`, `table`, `math`, `utf8` and `coroutine` libraries, and
`os.time`, `os.clock`, `os.date` and `os.difftime`.

## Finding log lines to react to

VRChat's log is in `%USERPROFILE%\AppData\LocalLow\VRChat\VRChat\output_log_*.txt`
(newest file = current session). Worlds made with Udon often write their own events there,
like SlashCo's `SLASHCO Game setup.`. Search the file for words you expect and match the
exact text in `on_vrchat_log`.

Please respect worlds that hide information on purpose: don't make add-ons that reveal
things the game keeps secret from players.
