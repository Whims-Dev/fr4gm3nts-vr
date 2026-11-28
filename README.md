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

Settings live in `driver_package/fragments/resources/settings/default.vrsettings`
(override in SteamVR's `steamvr.vrsettings` under `driver_fragments`).

## Debugging tools

- `bin\fvrctl.exe status | devices | display | keyframe | record <seconds>`
- `python tools\quest_capture.py` saves exactly what the headset is submitting
- `python tools\fake_headset.py` tests the PC side without a headset
