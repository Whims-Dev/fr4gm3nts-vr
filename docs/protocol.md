# FragmentsVR protocol (version 11)

The byte layout lives in [`protocol/fvr_protocol.h`](../protocol/fvr_protocol.h), which both the
PC driver and the Quest app compile. This page explains the flow. All values are
little-endian and packed. The PC and headset must speak the same version to stream; on a
mismatch the PC can only send the headset a newer app (see "App updates"), then drops the
connection (and logs both versions).

## Ports

| Port | Transport | Direction | Purpose |
|------|-----------|-----------|---------|
| 9943 | UDP | headset to broadcast, PC to headset | Discovery |
| 9944 | TCP | both | Session setup, settings, status, keyframe requests, haptics, clock pings |
| 9945 | UDP | PC to headset: video, game audio. Headset to PC: tracking, mic, eye/face | Real-time data |

The PC (inside SteamVR's `vrserver.exe`) listens on all three. Windows Firewall has to allow
`vrserver.exe` on private networks for the headset to reach it.

## Connecting

1. **Find the PC.** The headset broadcasts a `DiscoveryProbe` to `255.255.255.255:9943`
   about once a second. Each PC running FragmentsVR replies with a `DiscoveryAnnounce`
   carrying its name and ports.
2. **Open the session.** The headset connects over TCP and sends `Hello`: per-eye
   resolution, refresh rate, the exact FOV of each eye, and IPD. The PC applies these to
   the SteamVR headset and replies with `StreamConfig` (frame size, codec, fps, bitrate,
   foveation, and the FOV of the video, `videoFov`), then `HeadsetSettings`.
   `Hello` also carries `caps`, flags for what the headset has (eye tracking, face tracking,
   local dimming; `CapKnown` set, 0 means an old app, so the PC shows everything). The PC
   saves each headset's display per model and starts SteamVR with the union of them, so a
   headset whose view fits inside needs no restart; the Quest draws the layer with `videoFov`.
   The headset waits ~1.5 s for its reported IPD/FOV to stop changing before sending Hello.
3. **Start tracking.** The headset sends a `TrackingPacket` (head + both controllers) to
   UDP 9945 every display frame. The first one tells the PC where to send video and
   audio. Packets from any IP other than the control client's are ignored.
4. **Receive video and audio** (below). The headset also sends `HeadsetStatus` (battery)
   right away and every ~30 s.

One headset at a time: a new control connection replaces the old one.

## Control messages (TCP)

Each message is a `ControlHeader` (type, size) and `size` bytes of payload. Unknown types
are ignored, so either side can add messages.

| Type | Direction | Payload |
|------|-----------|---------|
| `Hello` | headset to PC | display description, first message |
| `StreamConfig` | PC to headset | reply to Hello |
| `RequestKeyframe` | headset to PC | none: a frame was lost |
| `Ping` / `Pong` | either way | clock offset and round trip |
| `Haptic` | PC to headset | a game asked a controller to vibrate |
| `HeadsetSettings` | PC to headset | after StreamConfig and on every change |
| `HeadsetStatus` | headset to PC | battery level and charging, Wi-Fi link speed / band / signal |
| `StreamFeedback` | headset to PC | frames received / lost every ~0.5 s, for auto bitrate |
| `AppUpdate` | PC to headset | a newer Quest app, in 32 KB pieces (version 11) |
| `HeadsetPerf` | headset to PC | GPU / CPU load, decode time, pose age, repeated frames, ~1/s |
| `HeadsetLog` | headset to PC | one line of the app's log (`HeadsetLogLine` + text): lines logged while disconnected follow on connect, and a crashed run's last lines (flag `PreviousRun`); the PC writes them to vrserver.txt as `headset: ...` |

## App updates (version 11)

The Quest app updates itself from the PC, so this part has to work between any two versions and
never changes: the discovery structs, `ControlHeader`, the `Hello` and `AppUpdate` types,
`Hello::version` (offset 0), `Hello::appVersionCode` (offset 116), `Hello::pendingUpdateCode`
(offset 120) and `AppUpdateChunk`.

- `Hello` ends with the app's Android versionCode and the versionCode of an update it already
  holds (0 = none). Version 10 and older Hellos are 116 bytes and have neither: those apps can't
  update themselves and need one install over USB.
- The PC carries an APK (`<install>\quest\FragmentsVR.apk`, its versionCode in
  `FragmentsVR.apk.version`). If that is newer than both Hello codes, it sends it as `AppUpdate`
  messages: `AppUpdateChunk` (versionCode, total size, offset, flags) + up to 32 KB each, in order.
- A headset of another protocol version still connects (it only takes `AppUpdate` from that PC,
  then waits 10 s before searching again). The PC sends the update with `AppUpdateRequired` and
  closes the connection; the headset installs it right away.
- Otherwise the update is sent after `HeadsetSettings` while streaming, and the app installs it
  when it is left (Home, another app, sleep, quit), so the next launch is the new version.
- The PC also notes discovery probes from apps of another version, so the settings panel can say
  what to do (reinstall over USB, or update the PC).

**HeadsetSettings** are the settings the headset applies itself; the PC (settings panel)
owns them and the headset just follows: sharpening, the color controls (gamma,
brightness, contrast, saturation, applied to the sRGB-encoded image), local dimming
(Auto asks the runtime for nothing, On/Off are requested every frame through
`XR_META_local_dimming`) debug flags (`DebugShowFovea` outlines each frame's sharp area; bits 8-9 are
the `MicMode`: voice call, speech or raw recording, ignored by older apps) and `compositorFilter`
(the headset compositor's own picture filter: 0 = the headset decides, otherwise 1 + mode, where
1 is off, 2 sharpening only, 3 super sampling + sharpening; it replaced a reserved field, so the
size and the protocol version are unchanged).

## Video

- HEVC Main, 4:2:0, Annex-B start codes, one access unit per frame, CBR with intra
  refresh (no periodic keyframes). Keyframes carry VPS/SPS/PPS.
- Each frame is sent as `VideoPacketHeader` + up to 1400 bytes per datagram. The header
  carries `trackingTimeUs` (the head pose the frame was rendered from, for the headset's
  reprojection) and `foveaCenter` (below).
- When a frame arrives incomplete, the headset drops it, waits for the next keyframe and
  sends `RequestKeyframe`.
- The frame is both eyes side by side, already composited by SteamVR (dashboard and
  overlays included). No lens distortion on the PC: the headset's compositor handles it.

### Foveated encoding

Each eye's view is packed so a dense (sharp) area gets more of the video's pixels than
the edges, separately on each axis (`EyeFoveation`, `FoveateAxis` / `UnfoveateAxis`).
`StreamConfig` gives the dense area's size and density. Since version 8 the area's
**center is chosen per frame** (it follows the eyes when eye tracking is on) and travels
in `VideoPacketHeader::foveaCenter` as 16-bit fractions of each eye's image. Both sides
rebuild that frame's packing with `MakeEyeFoveation(center, size, density)` from the
quantized numbers, so the headset always unpacks exactly what the PC packed. All-zero
centers mean "use `StreamConfig::foveation`" (the lens centers).

## Audio

Raw 16-bit PCM at 48 kHz, `AudioPacketHeader` + samples (no codec: stereo is ~1.5 Mbps).
Game sound goes PC to headset in 5 ms stereo packets; the microphone comes back in 10 ms
mono packets. Both sides keep a small jitter buffer.

## Tracking, eyes and face

- Poses are in OpenXR's `LOCAL_FLOOR` (or `STAGE`) space, which uses SteamVR's axes:
  +Y up, -Z forward, meters. Controller poses are OpenXR grip poses; the driver converts
  them to the Touch render model's origin.
- `sampleTimeUs` / `predictedTimeUs` are on the headset's clock; `Ping`/`Pong` estimates
  the offset.
- `FacePacket` (Quest Pro): per-eye gaze rotations in view space and the 70
  `XR_FB_face_tracking2` expression weights, at the display rate. The PC forwards them to
  VRChat's OSC (if enabled) and uses the gaze for foveation.
