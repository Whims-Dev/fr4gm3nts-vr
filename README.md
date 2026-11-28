# FragmentsVR

Wireless PC VR streaming from SteamVR to a Quest Pro, built as an alternative to
Steam Link and Virtual Desktop. SteamVR stays the runtime, so its dashboard and the
Steam overlay (including in-VR store purchases) work as usual.

- **PC:** a SteamVR driver (`driver/`) that renders through SteamVR's direct mode,
  encodes HEVC on the NVIDIA GPU (NVENC) and streams over Wi-Fi.
- **Quest:** a native OpenXR app (`quest/`) that finds the PC on its own, decodes in
  hardware, and sends head + controller tracking back.
- **Protocol:** [`protocol/fvr_protocol.h`](protocol/fvr_protocol.h), explained in
  [`docs/protocol.md`](docs/protocol.md).

## Features

- Automatic discovery (no IP to type), reconnects on its own
- 90 Hz, ~38 ms head-pose-to-display, frames tagged with their exact render pose
- Foveated encoding around each lens's optical center, plus sharpening
- Quest Pro controllers as SteamVR Oculus Touch controllers, with haptics
- Exact Quest Pro field of view and IPD passed to SteamVR

## Requirements

- Windows, SteamVR, an NVIDIA GPU (NVENC HEVC)
- Visual Studio Build Tools (C++), CMake, Ninja, Python 3
- For the Quest app: Android SDK + NDK r29, JDK 17, ADB
- A Quest Pro (other Quests should work but are untested)

## Build and run

```powershell
.\scripts\fetch_deps.ps1     # OpenVR SDK, NVENC headers, OpenXR loader (pinned versions)
.\scripts\build.ps1          # PC driver + fvrctl
.\scripts\register.ps1       # register the driver with SteamVR (-Remove to undo)
.\quest\build.ps1 -Install   # build, install and launch the Quest app over USB
```

Start SteamVR first, then open **FragmentsVR** on the headset (Unknown Sources).
While this driver is registered, Steam Link's driver won't activate; unregister to
switch back.

## Settings

Open the SteamVR dashboard: the **FragmentsVR** tab has audio (mic gain, game volume),
picture (bitrate, sharpening, foveation, encoder quality) and controller-alignment
settings, plus live status. Most apply immediately; ones marked "restart SteamVR" apply
on the next start. The same panel opens on the desktop with
`driver_package\fragments\bin\win64\fvr_settings.exe --desktop`.

Values are saved in SteamVR's `steamvr.vrsettings` under `driver_fragments`; defaults
live in `driver_package/fragments/resources/settings/default.vrsettings`.

## Debugging tools

- `bin\fvrctl.exe status | devices | display | settings | set <key> <value> | keyframe | record <seconds>`
- `python tools\quest_capture.py` saves exactly what the headset is submitting
- `python tools\fake_headset.py` tests the PC side without a headset
