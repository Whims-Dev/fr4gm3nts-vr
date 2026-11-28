# FragmentsVR protocol (version 1)

The byte layout lives in [`protocol/fvr_protocol.h`](../protocol/fvr_protocol.h), which both the
PC driver and the Quest app compile. This page explains the flow.

## Ports

| Port | Transport | Direction | Purpose |
|------|-----------|-----------|---------|
| 9943 | UDP | headset → broadcast, PC → headset | Discovery |
| 9944 | TCP | both | Session setup, keyframe requests, clock pings |
| 9945 | UDP | PC → headset: video; headset → PC: tracking | Real-time data |

The PC (inside SteamVR's `vrserver.exe`) listens on all three. Windows Firewall has to allow
`vrserver.exe` on private networks for the headset to reach it.

## Connecting

1. **Find the PC.** The headset broadcasts a `DiscoveryProbe` to `255.255.255.255:9943`
   about once a second. Each PC running FragmentsVR replies with a `DiscoveryAnnounce`
   carrying its name and ports. With one PC on the network, the headset connects straight
   away; with several it can show a list.
2. **Open the session.** The headset connects over TCP to the control port and sends
   `Hello` with its display: per-eye resolution, refresh rate, the exact FOV of each eye,
   and IPD. The PC applies these to the SteamVR headset and replies with
   `StreamConfig` (frame size, codec, fps, bitrate).
3. **Start tracking.** The headset sends a `TrackingPacket` to UDP 9945 every display
   frame. The first one tells the PC where to send video. Packets from any IP other
   than the control client's are ignored.
4. **Receive video.** The PC sends every encoded frame as `VideoPacketHeader` + up to
   1400 bytes of payload per datagram. Each header also carries the timestamp of the head
   pose the frame was rendered from (`trackingTimeUs`), for the headset's reprojection. The first frame of a session is a keyframe.

One headset at a time: a new control connection replaces the old one.

## Video

- HEVC Main, 4:2:0, Annex-B start codes, one access unit per frame.
- The frame is both eyes side by side (left eye on the left), already composited by
  SteamVR, including the dashboard and Steam overlay. No lens distortion is applied on
  the PC: the headset's compositor handles its own lenses.
- Keyframes carry VPS/SPS/PPS, so decoding can start at any keyframe.
- There are no automatic keyframes. When a frame arrives incomplete, the headset drops
  it, waits for the next keyframe, and sends `RequestKeyframe` over TCP.
  (Intra-refresh, to avoid big keyframes, is a later improvement.)

## Tracking

- Poses are in OpenXR's `LOCAL_FLOOR` (or `STAGE`) space, which uses the same axes as
  SteamVR: +Y up, -Z forward, meters. The PC passes them through unchanged.
- `sampleTimeUs` / `predictedTimeUs` are on the headset's clock. `Ping`/`Pong` on the
  control channel lets the PC estimate the clock offset and round-trip time.
- While tracking packets are arriving, they drive the SteamVR headset pose. If they stop
  for 0.5 s, the pose falls back to the PC preview window's mouse controls.
