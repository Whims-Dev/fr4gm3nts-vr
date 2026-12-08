"""Grab what the FragmentsVR Quest app is submitting to the headset's compositor.

Asks the running app (over ADB) to save both eye images and its layer info, pulls
them, and writes a side-by-side PNG. Only touches the app's own files folder.

    python tools/quest_capture.py            -> recordings/quest_capture_<time>/
    python tools/quest_capture.py --pull     -> fetch one taken in the headset (test build: both sticks clicked)
"""
import os
import shutil
import struct
import subprocess
import sys
import time
import zlib

PKG = "com.fragmentsvr.client"
DEVICE_DIR = f"/sdcard/Android/data/{PKG}/files"


def adb_path():
    found = shutil.which("adb")
    return found or r"C:\platform-tools\adb.exe"


def adb(*args, check=True):
    r = subprocess.run([adb_path(), *args], capture_output=True, text=True)
    if check and r.returncode != 0:
        raise RuntimeError(f"adb {' '.join(args)} failed: {r.stderr.strip() or r.stdout.strip()}")
    return r.stdout


def read_rgba(path):
    with open(path, "rb") as f:
        magic, w, h = struct.unpack("<III", f.read(12))
        if magic != 0x43525646:
            raise ValueError(f"{path}: not a FragmentsVR capture")
        return w, h, f.read()


def write_png(path, w, h, rgb_rows):
    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    raw = b"".join(b"\x00" + row for row in rgb_rows)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def half_rgb_rows(w, h, rgba):
    """Every other pixel and row, alpha dropped: a quarter-size RGB image."""
    stride = w * 4
    rows = []
    for y in range(0, h - 1, 2):
        row = rgba[y * stride:(y + 1) * stride]
        rows.append(b"".join(row[x:x + 3] for x in range(0, stride, 8)))
    return w // 2, len(rows), rows


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out_dir = os.path.join(root, "recordings", time.strftime("quest_capture_%Y%m%d_%H%M%S"))
    os.makedirs(out_dir, exist_ok=True)

    if not adb("shell", "pidof", PKG, check=False).strip():
        print("FragmentsVR isn't running on the headset.")
        return 1
    if "--pull" in sys.argv:  # one taken in the headset (both thumbsticks clicked, test build): just fetch it
        if "capture_done" not in adb("shell", "ls", DEVICE_DIR, check=False):
            print("No capture taken in the headset yet.")
            return 2
    else:
        adb("shell", "rm", "-f", f"{DEVICE_DIR}/capture_done")
        adb("shell", "touch", f"{DEVICE_DIR}/capture_request")

    deadline = time.time() + 6
    while time.time() < deadline:
        if "capture_done" in adb("shell", "ls", DEVICE_DIR, check=False):
            break
        time.sleep(0.3)
    else:
        print("The app didn't answer (is the headset being worn? it only renders while awake).")
        return 2

    if "--pull" in sys.argv:  # numbered ones from the controllers (capture_3_eye0.rgba ...): one folder each
        listing = adb("shell", "ls", DEVICE_DIR, check=False).split()
        tags = sorted({n[len("capture_"):-len("_eye0.rgba")] for n in listing
                       if n.startswith("capture_") and n.endswith("_eye0.rgba")})
        if tags:
            for tag in tags:
                sub = os.path.join(out_dir, f"capture_{tag}")
                os.makedirs(sub, exist_ok=True)
                for n in ("eye0.rgba", "eye1.rgba", "info.txt"):
                    adb("pull", f"{DEVICE_DIR}/capture_{tag}_{n}", os.path.join(sub, f"capture_{n}"), check=False)
                write_eyes(sub)
            print(f"pulled {len(tags)} numbered captures into {out_dir}")
            return 0

    names = ["capture_eye0.rgba", "capture_eye1.rgba", "capture_info.txt"]
    for n in names:
        adb("pull", f"{DEVICE_DIR}/{n}", os.path.join(out_dir, n), check=False)
    write_eyes(out_dir)
    return 0


def write_eyes(out_dir):
    halves = []
    for eye in (0, 1):
        p = os.path.join(out_dir, f"capture_eye{eye}.rgba")
        if os.path.exists(p):
            w, h, data = read_rgba(p)
            halves.append(half_rgb_rows(w, h, data))
    if len(halves) == 2:
        (w0, h0, r0), (w1, h1, r1) = halves
        gap = b"\xff\x00\xff" * 8  # magenta divider between the eyes
        rows = [a + gap + b for a, b in zip(r0, r1)]
        png = os.path.join(out_dir, "eyes.png")
        write_png(png, w0 + 8 + w1, min(h0, h1), rows)
        print(f"wrote {png}  (left eye | right eye, half size)")
    else:
        print("eye images missing (the app may not have rendered that frame)")

    info = os.path.join(out_dir, "capture_info.txt")
    if os.path.exists(info):
        print(open(info).read())


if __name__ == "__main__":
    sys.exit(main())
