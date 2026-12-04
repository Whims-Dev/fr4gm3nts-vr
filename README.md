# FragmentsVR

Wireless PC VR streaming from SteamVR to a Quest Pro or Quest 2, built as an alternative to
Steam Link and Virtual Desktop. SteamVR stays the runtime, so its dashboard and the
Steam overlay (including in-VR store purchases) work as usual.

- **PC:** a SteamVR driver (`driver/`) that renders through SteamVR's direct mode,
  encodes HEVC on the NVIDIA GPU (NVENC) and streams over Wi-Fi, plus a settings panel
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
- Quest Pro eye and face tracking to VRChat over OSC
- Display controls: local dimming, gamma, brightness, contrast, saturation, and the headset's own
  picture filter (off, sharpening, or sharpening + super sampling)
- Headset battery in SteamVR and the panel
- Headset-aware: Quest Pro and Quest 2 tested (Quest 3/3S should work, untested). The panel hides eye/face
  settings on headsets without them, and switching headsets needs no SteamVR restart (the driver starts
  with the union of the headsets it has seen)
- Each headset's field of view and IPD passed to SteamVR
- Troubleshooting on the panel's Overview: what's wrong (GPU, Wi-Fi, encoder, VRAM...) and what to do
- Add-ons: Lua scripts that react to VRChat's log and show things on a wrist display you
  place by grabbing it (see [`addons/README.md`](addons/README.md)); includes a SlashCo
  round timer with the round's special items

## Install

Run `FragmentsVR-Setup-<version>.exe`. It checks your PC (SteamVR, an NVIDIA card with NVENC,
your network), installs the driver and settings panel for your user (no admin needed), registers
the driver with SteamVR, and installs the Quest app on a headset plugged in over USB (Quest
developer mode needed; the installer walks through it). Close SteamVR first.

To remove it, use *Installed apps* in Windows settings, or run `uninstall.exe` in the install
folder. It asks first, and can also remove your settings and add-ons (both off by default).

Installer switches: `/dryrun` (every screen works, nothing is installed), `/silent` (no window),
`/dir=<folder>`, `/skipreg` (leave SteamVR's driver list alone), `/uninstall`.

Start SteamVR first, then open **FragmentsVR** on the headset: Library, the filter at the top
right, **Unknown Sources**. While this driver is registered, Steam Link's driver won't activate;
uninstall to switch back. The PC driver and Quest app must be the same protocol version.

## Requirements (building from source)

- Windows, SteamVR, an NVIDIA GPU (NVENC HEVC). AMD and Intel cards are not supported yet.
- Visual Studio Build Tools (C++), CMake, Ninja, Python 3
- For the Quest app: Android SDK + NDK r29, JDK 17, ADB
- A Quest Pro or Quest 2 (Quest 3/3S untested; eye/face tracking needs a Quest Pro)

## Build and run

```powershell
.\scripts\fetch_deps.ps1     # OpenVR SDK, NVENC headers, OpenXR loader, Dear ImGui (pinned versions)
.\scripts\build.ps1          # PC driver, settings panel, fvrctl, the installer program
.\quest\build.ps1            # the Quest app (add -Install to also put it on a plugged-in headset)
.\scripts\make_installer.ps1 # build\installer\FragmentsVR-Setup-<version>.exe (needs both builds above)
```

To run your own build without installing it: `.\scripts\register.ps1` registers
`driver_package\fragments` with SteamVR (`-Remove` to undo); don't have it and an installed copy
registered at the same time (the installer replaces a development registration for you).

## Settings

Open the SteamVR dashboard: the **FragmentsVR** tab shows live stats (frame rate,
bitrate, encode time, tracking, battery) and has pages for Picture, Display, Audio
(with live level meters), Controllers and Face & eyes. Most settings apply immediately;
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
