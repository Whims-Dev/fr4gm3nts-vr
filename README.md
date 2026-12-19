# FragmentsVR

Wireless PC VR streaming from SteamVR to a Quest Pro, Quest 2 or Quest 3, built as an alternative to
Steam Link and Virtual Desktop. SteamVR stays the runtime, so its dashboard and the
Steam overlay (including in-VR store purchases) work as usual.

- **PC:** a SteamVR driver (`driver/`) that renders through SteamVR's direct mode,
  encodes HEVC on the GPU (NVENC on NVIDIA, AMF on AMD) and streams over Wi-Fi, plus a settings panel
  (`tools/fvr_settings/`) in the SteamVR dashboard.
- **Quest:** a native OpenXR app (`quest/`) that finds the PC on its own, decodes in
  hardware, and sends head, controller, eye and face tracking back.
- **Protocol:** [`protocol/fvr_protocol.h`](protocol/fvr_protocol.h), explained in
  [`docs/protocol.md`](docs/protocol.md).

## Features

- Automatic discovery (no IP to type), reconnects on its own
- 90 Hz, ~40 ms head-pose-to-display, frames tagged with their exact render pose
- Foveated encoding whose sharp area follows your eyes (Quest Pro eye tracking), plus sharpening
- Quest Pro controllers as SteamVR Oculus Touch controllers, with haptics and finger
  curl (skeletal input) from the touch sensors
- Game audio to the headset and the headset mic back to the PC, through Steam's virtual audio devices
  (the installer adds them from your Steam install when they're missing: no Steam Link or Remote Play needed)
- Quest Pro eye and face tracking to VRChat over OSC
- Display controls: local dimming, gamma, brightness, contrast, saturation, and the headset's own
  picture filter (off, sharpening, or sharpening + super sampling)
- Headset battery in SteamVR and the panel
- Wrist watch: the time, live stats and buttons on your wrist, with cards you can pull off and leave in the room
  (performance, Now playing with lyrics, soundboard, files, notifications). Up to 7 favorite buttons sit in its
  dock, and the dots open a card with all of them, add-ons' included
- Voice changer (Gadgets page): built-in voices, or your own from layers and effects, heard by everything that uses the
  Steam mic. **Voice Lab** is an optional desktop app to make and try voices without VR
- Soundboard: play sounds through your mic, from your own files or found on YouTube
- Viewfinder: frame a shot with both hands to take a photo or record a GIF, then crop or caption it
- Notifications from Windows and other apps in VR
- Updates: the panel looks for a newer release on GitHub (once a day, can be turned off on the Overview page). **Update now**
  downloads its installer, verifies the SHA-256 published beside it, closes the game and SteamVR normally, installs
  and starts SteamVR again. Nothing installs without that click
- The Quest app updates itself over Wi-Fi: the PC sends its newer copy when the headset connects, and the app installs
  it the next time you leave it (no prompts after the installer's first install)
- Play space: move the room by holding the right stick (Space drag), turn or flip it with the left (Space rotate,
  upside down included), gravity with Moon / Mars / Earth / Jupiter strength and throw momentum
- Headset-aware: Quest Pro, Quest 2 and Quest 3 tested (Quest 3S should work, untested). The panel hides eye/face
  settings on headsets without them. SteamVR starts with the last headset's display, so switching to another
  headset takes one SteamVR restart (the panel offers it); Display, "Ready for your other headsets" starts with every
  headset it has seen instead, at the cost of rendering more pixels
- Each headset's field of view and IPD passed to SteamVR
- Troubleshooting on the panel's Overview: what's wrong (GPU, Wi-Fi, encoder, VRAM...) and what to do
- Add-on store: the Add-ons page lists free add-ons kept in this repository (`addons/store.json`). Get / Update downloads one into your add-ons folder after checking its SHA-256; an update keeps your old copy as `.bak`. Run `scripts\make_store.ps1` after changing an add-on and push `addons/` so the list matches the files
- Updates never lose your data: the installer deletes only files an earlier version installed and no longer ships (`installed_files.txt`), and your settings and add-ons in Documents are never touched
- Add-ons: Lua scripts that react to VRChat's log (or anything else on the PC) and show things on the wrist watch,
  post notifications, read device batteries and have their own settings (see [`addons/README.md`](addons/README.md)).
  None are installed by default: get them from the store on the Add-ons page

## Status and limits

FragmentsVR is an early beta made and tested by one person. What to expect:

- **NVIDIA or AMD graphics cards.** Video is encoded with NVENC on NVIDIA and AMF on AMD. AMD
  support is new and has not been tried on a real AMD card yet. Intel is not supported; the
  installer says so and stops. To check a PC's encoder without SteamVR or a headset, run
  `fvr_enctest.exe` from the install folder (`fragments\bin\win64`): it encodes a few seconds
  of test video and writes a log to `%TEMP%\FragmentsVR-enctest`.
- **Tested headsets:** Quest Pro, Quest 2 and Quest 3. Quest 3S should work but has never been tried.
  Eye and face tracking need a Quest Pro.
- **Windows only**, with SteamVR as the runtime. Tested on Windows 11 on a single PC so far; the
  installer has not been tried on a clean machine.
- **Installing needs Quest developer mode** (USB debugging) and a USB cable. The installer walks you
  through it.
- The installer is not code-signed, so Windows SmartScreen may warn about it.
- Bugs and rough edges are likely. Please open an issue with what you saw and the log
  (`vrserver.txt` lines containing `fragments:`).

## Install

Run `FragmentsVR-Setup-<version>.exe`. It checks your PC (SteamVR, an NVIDIA or AMD card's video encoder,
your network), installs the driver and settings panel for your user (no admin needed), registers
the driver with SteamVR, and installs the Quest app on a headset plugged in over USB (Quest
developer mode needed; the installer walks through it). Close SteamVR first.

To remove it, use *Installed apps* in Windows settings, or run `uninstall.exe` in the install
folder. It asks first, and can also remove your settings and add-ons (both off by default).

Installer switches: `/dryrun` (every screen works, nothing is installed), `/silent` (no window),
`/dir=<folder>`, `/skipreg` (leave SteamVR's driver list alone), `/uninstall`, `/update` (the panel's
one-click update: no window, closes and restarts SteamVR), and `/quest` on the installed
`uninstall.exe` (only the Your Quest page).

The Quest install also gives the app its permissions (microphone, and eye and face tracking on Quest
Pro; you can turn them off in the headset's settings) and lets it install its own updates, so after
"Allow USB debugging" nothing in the headset asks for anything.

Start SteamVR first, then open **FragmentsVR** on the headset: Library, the filter at the top
right, **Unknown Sources**. While this driver is registered, Steam Link's driver won't activate;
uninstall to switch back. The Quest app keeps itself up to date from the PC. A Quest app from
0.1.1-beta or older can't: the panel says so and its **Install on my Quest** button reinstalls it
over USB once.

## Requirements (building from source)

- Windows, SteamVR, an NVIDIA GPU (NVENC HEVC) or AMD GPU (AMF HEVC). Intel cards are not supported yet.
- Visual Studio Build Tools (C++), CMake, Ninja, Python 3
- For the Quest app: Android SDK + NDK r29, JDK 17, ADB
- A Quest Pro, Quest 2 or Quest 3 (Quest 3S untested; eye/face tracking needs a Quest Pro)

## Build and run

```powershell
.\scripts\fetch_deps.ps1     # OpenVR SDK, NVENC + AMF headers, OpenXR loader, Dear ImGui, Lua (pinned versions)
.\scripts\build.ps1          # PC driver, settings panel, fvrctl, fvr_enctest, the installer program
.\quest\build.ps1            # the Quest app (add -Install to also put it on a plugged-in headset)
.\scripts\make_installer.ps1 # build\installer\FragmentsVR-Setup-<version>.exe (needs both builds above)
```

To run your own build without installing it: `.\scripts\register.ps1` registers
`driver_package\fragments` with SteamVR (`-Remove` to undo); don't have it and an installed copy
registered at the same time (the installer replaces a development registration for you).

## Settings

Open the SteamVR dashboard: the **FragmentsVR** tab has an Overview with live stats (frame rate,
bitrate, encode time, tracking, battery, the headset's own load) and pages for Picture, Display, Audio
(with live level meters), Controllers, Play space, Face & eyes (headsets with eye or face tracking), Watch,
Gadgets (viewfinder and voice changer), Notifications, Add-ons and Debug. Most settings apply immediately;
ones marked "restart SteamVR" apply on the next start. Each changed setting has a
reset-to-default button.

- `fvr_settings.exe --desktop`: the same panel in a desktop window
- `fvr_settings.exe --vrview`: a desktop mirror of the headset view (SteamVR's own
  VR View stays black with direct-mode drivers); also a button on the Overview page
- `fvr_settings.exe --screenshot out.png [--page N] [--vr] [--demo]`: render a page to a PNG
- `fvr_settings.exe --test-addons "<VRChat log>"`: replay a saved VRChat log through the
  add-ons and write every change to the wrist display to `fvr_addon_test.log`

(all in `driver_package\fragments\bin\win64\`). Values are saved in SteamVR's
`steamvr.vrsettings` under `driver_fragments`.

## Debugging tools

- `bin\fvrctl.exe status | devices | display | settings | set <key> <value> | keyframe | record <seconds>`
- Picture, "Show the sharp area (debug)": outlines the foveated area in the headset
- `python tools\quest_capture.py` saves exactly what the headset is submitting
- `python tools\fake_headset.py` tests the PC side without a headset
- `scripts\check_panel.ps1 -Save` before a change to the panel, and without `-Save` after building it: draws every page
  and card with both and lists what looks different

## Credits

Built on Dear ImGui, Lua, the OpenVR SDK, NVIDIA's codec headers, AMD's AMF headers, the OpenXR loader and Android's adb.
FragmentsVR is MIT licensed ([`LICENSE`](LICENSE)). The licenses of the software it builds on are in
[`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md), which the installer also installs.
