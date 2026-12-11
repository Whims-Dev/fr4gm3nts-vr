"""Fake headset for testing the PC side of FragmentsVR without a Quest.

Does what the Quest app does (see docs/protocol.md): finds the PC by broadcast,
opens the control session with a Quest Pro-like Hello, sends head tracking at the
display rate (a slow left-right head sweep, so the SteamVR preview window visibly
turns), receives and reassembles video, asks for a keyframe after any loss, and
optionally saves the received stream to an .h265 file. Like the app, it reports how
the stream is arriving every 0.5 s (StreamFeedback), so the PC's automatic bitrate
behaves as it would with a headset. It reports 0 as its app version, so the PC never
sends it an app update.

The summary includes each frame's spread: first to last packet arriving, which shows
the driver's video pacing ("fvrctl pacing N").

    python tools/fake_headset.py --seconds 10 --record recordings/received.h265
"""
import argparse
import math
import os
import re
import socket
import struct
import threading
import time

def protocol_version():
    # Read from the shared header, so the fake headset can't fall behind the driver again.
    here = os.path.dirname(os.path.abspath(__file__))
    with open(os.path.join(here, "..", "protocol", "fvr_protocol.h"), encoding="utf-8") as f:
        return int(re.search(r"kVersion\s*=\s*(\d+)", f.read()).group(1))


VERSION = protocol_version()
DISCOVERY_PORT = 9943

# struct layouts mirror protocol/fvr_protocol.h (little-endian, packed)
PROBE = struct.Struct("<4sH")
ANNOUNCE = struct.Struct("<4sHHH64s")
CONTROL_HEADER = struct.Struct("<HHI")
HELLO = struct.Struct("<HHIIf8ff64sII")  # ... deviceName, appVersionCode, pendingUpdateCode
STREAM_CONFIG = struct.Struct("<IIIfIII16fff8f")  # ... foveation[2], foveationSize, foveationDensity, videoFov[2]
STREAM_FEEDBACK = struct.Struct("<IIfI")  # framesOk, framesLost, rttMs, flags
PING = struct.Struct("<Q")
PONG = struct.Struct("<QQ")
VIDEO_HEADER = struct.Struct("<BBHHHIIQ4H")  # ... trackingTimeUs, foveaCenter[4]
TRACKING = struct.Struct("<B3xIQQ13f152x")  # head + two zeroed (inactive) controllers

CT_HELLO, CT_STREAM_CONFIG, CT_REQUEST_KEYFRAME, CT_PING, CT_PONG = 1, 2, 3, 4, 5
CT_STREAM_FEEDBACK, CT_APP_UPDATE = 9, 10
CT_HEADSET_LOG = 12
HEADSET_LOG_LINE = struct.Struct("<BBHI")  # level (1 info, 2 warning, 3 error), flags (1 = previous run), -, ageMs
ST_VIDEO, ST_TRACKING = 1, 2
VIDEO_FLAG_KEYFRAME = 1
TRACKING_HEAD_VALID = 1

assert HELLO.size == 124 and STREAM_CONFIG.size == 132 and TRACKING.size == 228 and VIDEO_HEADER.size == 32 \
    and ANNOUNCE.size == 74 and STREAM_FEEDBACK.size == 16


def now_us():
    return time.perf_counter_ns() // 1000


def discover(timeout=2.0, target=None):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.settimeout(0.3)
    probe = PROBE.pack(b"FVRQ", VERSION)
    targets = [target] if target else ["255.255.255.255", "127.0.0.1"]
    deadline = time.time() + timeout
    while time.time() < deadline:
        for t in targets:
            s.sendto(probe, (t, DISCOVERY_PORT))
        try:
            data, addr = s.recvfrom(256)
        except (socket.timeout, ConnectionResetError):  # (Windows: a probe nobody listened for)
            continue
        if len(data) >= ANNOUNCE.size:
            magic, ver, control, stream, name = ANNOUNCE.unpack_from(data)
            if magic == b"FVRA":
                if ver != VERSION:
                    print(f"warning: the PC speaks protocol {ver}, this fake headset {VERSION}: "
                          "it will close the connection (rebuild/reinstall the driver?)")
                return addr[0], control, stream, name.split(b"\0")[0].decode(errors="replace"), ver
    return None


class Control:
    def __init__(self, host, port):
        self.sock = socket.create_connection((host, port), timeout=3)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.lock = threading.Lock()
        self.buf = b""

    def send(self, msg_type, payload=b""):
        with self.lock:
            self.sock.sendall(CONTROL_HEADER.pack(msg_type, 0, len(payload)) + payload)

    def recv(self, timeout=None):
        self.sock.settimeout(timeout)
        while True:
            if len(self.buf) >= CONTROL_HEADER.size:
                t, _, size = CONTROL_HEADER.unpack_from(self.buf)
                if len(self.buf) >= CONTROL_HEADER.size + size:
                    payload = self.buf[CONTROL_HEADER.size:CONTROL_HEADER.size + size]
                    self.buf = self.buf[CONTROL_HEADER.size + size:]
                    return t, payload
            chunk = self.sock.recv(65536)
            if not chunk:
                raise ConnectionError("PC closed the control connection")
            self.buf += chunk


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=10)
    ap.add_argument("--record", help="write the received HEVC stream here")
    ap.add_argument("--pc", help="skip broadcast and probe this address directly")
    ap.add_argument("--fps", type=float, default=90)
    ap.add_argument("--app", type=int, default=0, metavar="N",
                    help="claim to be Quest app N (an older one gets sent the PC's app update; 0 = never)")
    ap.add_argument("--log-test", type=int, default=0, metavar="N",
                    help="also send N log lines like the app (a crashed run's tail, an old warning, then a burst)")
    args = ap.parse_args()

    found = discover(target=args.pc)
    if not found:
        print("No FragmentsVR PC answered the discovery probe. Is SteamVR running with the driver?")
        return 1
    host, control_port, stream_port, name, ver = found
    print(f"found '{name}' at {host} (protocol {ver}, control {control_port}, stream {stream_port})")

    ctl = Control(host, control_port)
    # Quest Pro-ish display: ~1800x1920 per eye, asymmetric FOV, 64 mm IPD
    fov = [-math.radians(54), math.radians(43), math.radians(44), -math.radians(53),   # left eye
           -math.radians(43), math.radians(54), math.radians(44), -math.radians(53)]   # right eye
    hello = HELLO.pack(VERSION, 0, 1800, 1920, args.fps, *fov, 0.064, b"FakeHeadset (PC test)", args.app, 0)
    ctl.send(CT_HELLO, hello)
    try:
        t, payload = ctl.recv(timeout=3)
    except ConnectionError:
        print("The PC closed the connection after Hello (protocol mismatch? see vrserver.txt)")
        return 1
    assert t == CT_STREAM_CONFIG, f"expected StreamConfig, got {t}"
    width, height, codec, fps, bitrate, eye_w, eye_h, *_fov = STREAM_CONFIG.unpack_from(payload)
    print(f"stream config: {width}x{height} codec {codec} @ {fps:.0f} fps, {bitrate/1e6:.0f} Mbps")

    if args.log_test:
        def log_line(level, flags, age_ms, text):
            ctl.send(CT_HEADSET_LOG, HEADSET_LOG_LINE.pack(level, flags, 0, age_ms) + text.encode())
        log_line(2, 1, 0, "(the app's previous run stopped without a normal exit: a crash, or the headset closed it; its last lines follow)")
        log_line(3, 1, 0, "crash: signal 11")
        log_line(2, 0, 30000, "control connection stalled or lost")
        log_line(1, 0, 0, "line\nwith a break\tand tab")
        for i in range(args.log_test):
            log_line(1, 0, 0, f"burst line {i}")

    udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 * 1024 * 1024)
    udp.bind(("0.0.0.0", 0))
    udp.settimeout(0.5)

    running = True
    rtts = []
    counts = {"ok": 0, "lost": 0}  # since the last StreamFeedback
    counts_lock = threading.Lock()

    def tracking_loop():
        period = 1.0 / args.fps
        start = time.perf_counter()
        n = 0
        while running:
            t = time.perf_counter() - start
            yaw = math.radians(30) * math.sin(t * 2 * math.pi / 4.0)       # +/-30 deg over 4 s
            yaw_rate = math.radians(30) * (2 * math.pi / 4.0) * math.cos(t * 2 * math.pi / 4.0)
            q = (0.0, math.sin(yaw / 2), 0.0, math.cos(yaw / 2))            # x, y, z, w
            pose = (0.0, 1.6, 0.0, *q, 0.0, 0.0, 0.0, 0.0, yaw_rate, 0.0)
            udp.sendto(TRACKING.pack(ST_TRACKING, TRACKING_HEAD_VALID, now_us(), 0, *pose), (host, stream_port))
            n += 1
            time.sleep(max(0.0, start + n * period - time.perf_counter()))

    def control_reader():
        # Everything the PC sends: Pong is used, the rest (HeadsetSettings, Haptic, ...) skipped.
        while running:
            try:
                t, payload = ctl.recv(timeout=1.0)
            except socket.timeout:
                continue
            except (OSError, ConnectionError):
                return
            if t == CT_PONG:
                echoed, _ = PONG.unpack(payload)
                rtts.append((now_us() - echoed) / 1000.0)

    def control_writer():
        # Like the app: StreamFeedback every 0.5 s, a Ping every second.
        n = 0
        while running:
            time.sleep(0.5)
            with counts_lock:
                ok, lost_now = counts["ok"], counts["lost"]
                counts["ok"] = counts["lost"] = 0
            try:
                ctl.send(CT_STREAM_FEEDBACK, STREAM_FEEDBACK.pack(ok, lost_now, rtts[-1] if rtts else 0.0, 0))
                if n % 2 == 0:
                    ctl.send(CT_PING, PING.pack(now_us()))
            except OSError:
                return
            n += 1

    threading.Thread(target=tracking_loop, daemon=True).start()
    threading.Thread(target=control_reader, daemon=True).start()
    threading.Thread(target=control_writer, daemon=True).start()

    out = open(args.record, "wb") if args.record else None
    frames = {}               # frameIndex -> [packetCount, received, chunks, flags, first packet time]
    spreads = []              # ms from a frame's first to its last packet (complete frames)
    newest_done = -1
    complete = lost = keyframes = bytes_rx = packets_rx = 0
    waiting_for_keyframe = True
    arrival_gaps, last_arrival = [], None
    first_frame_time = None
    t_end = time.time() + args.seconds

    while time.time() < t_end:
        try:
            data, _ = udp.recvfrom(2048)
        except (socket.timeout, ConnectionResetError):  # (Windows: tracking sent before the PC listened)
            continue
        if len(data) < VIDEO_HEADER.size or data[0] != ST_VIDEO:
            continue
        _, flags, index, count, _, frame_index, frame_size, _tracking_us, *_fovea = VIDEO_HEADER.unpack_from(data)
        packets_rx += 1
        if frame_index <= newest_done:
            continue  # late packet of a frame we already finished or gave up on
        entry = frames.get(frame_index)
        if entry is None:
            entry = frames[frame_index] = [count, 0, [None] * count, flags, time.perf_counter()]
        if entry[2][index] is None:
            entry[2][index] = data[VIDEO_HEADER.size:]
            entry[1] += 1
        if entry[1] < entry[0]:
            continue

        # Frame complete. Anything older still incomplete is lost.
        for old in [k for k in frames if k < frame_index]:
            del frames[old]
            lost += 1
            with counts_lock:
                counts["lost"] += 1
            if not waiting_for_keyframe:
                waiting_for_keyframe = True
                ctl.send(CT_REQUEST_KEYFRAME)
        payload = b"".join(entry[2])
        del frames[frame_index]
        newest_done = frame_index
        if len(payload) != frame_size:
            lost += 1
            continue
        is_key = bool(entry[3] & VIDEO_FLAG_KEYFRAME)
        if waiting_for_keyframe and not is_key:
            continue
        waiting_for_keyframe = False

        now = time.perf_counter()
        spreads.append((now - entry[4]) * 1000)
        with counts_lock:
            counts["ok"] += 1
        if last_arrival is not None:
            arrival_gaps.append((now - last_arrival) * 1000)
        last_arrival = now
        first_frame_time = first_frame_time or now
        complete += 1
        keyframes += is_key
        bytes_rx += len(payload)
        if out:
            out.write(payload)

    running = False
    if out:
        out.close()

    elapsed = (last_arrival - first_frame_time) if complete > 1 else 0
    print(f"received {complete} complete frames ({keyframes} keyframes), {lost} lost, {packets_rx} packets")
    if elapsed:
        gaps = sorted(arrival_gaps)
        p99 = gaps[int(len(gaps) * 0.99) - 1] if gaps else 0
        print(f"rate {complete/elapsed:.1f} fps, {bytes_rx*8/elapsed/1e6:.1f} Mbps; "
              f"frame gap avg {sum(gaps)/len(gaps):.2f} ms, p99 {p99:.2f} ms, max {gaps[-1]:.2f} ms")
    if spreads:
        sp = sorted(spreads)
        print(f"frame spread (first to last packet): median {sp[len(sp)//2]:.2f} ms, "
              f"p90 {sp[int(len(sp)*0.9)]:.2f} ms, max {sp[-1]:.2f} ms")
    if rtts:
        print(f"control round trip: {min(rtts):.2f} ms min, {sum(rtts)/len(rtts):.2f} ms avg")
    if out:
        print(f"saved {args.record}")
    return 0 if complete > 0 else 2


if __name__ == "__main__":
    raise SystemExit(main())
