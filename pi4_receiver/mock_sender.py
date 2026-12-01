#!/usr/bin/env python3
"""Mock X-Plane 12 G1000Streamer sender for testing pi4_receiver without X-Plane.

Serves synthetic 1024x768 PFD & MFD JPEG frames over TCP using the exact 8-byte
"G100" + uint32 big-endian framing protocol, including 0-length heartbeat support.

Licensed under the Apache License, Version 2.0.
"""

import argparse
import io
import math
import socket
import struct
import threading
import time
from PIL import Image, ImageDraw

MAGIC = b"G100"


def render_pfd_jpeg(tick: int, width: int, height: int, quality: int) -> bytes:
    im = Image.new("RGB", (width, height), (18, 22, 28))
    d = ImageDraw.Draw(im)
    bank = 14.0 * math.sin(tick * 0.08)
    pitch_px = int(35 * math.sin(tick * 0.05))
    cy = height // 2 + pitch_px
    # Sky & ground horizon
    d.rectangle((0, 0, width, max(0, cy)), fill=(38, 118, 205))
    d.rectangle((0, max(0, cy), width, height), fill=(118, 76, 36))
    d.line([(0, cy), (width, cy)], fill=(255, 255, 255), width=3)
    # PFD tapes & softkeys
    d.rectangle((40, 120, 160, height - 120), fill=(15, 20, 28), outline=(190, 200, 210), width=2)
    d.rectangle((width - 170, 120, width - 40, height - 120), fill=(15, 20, 28), outline=(190, 200, 210), width=2)
    d.text((60, 24), f"G1000 PFD MOCK | FRAME {tick:05d} | BANK {bank:+05.1f}", fill=(0, 255, 140))
    d.rectangle((0, height - 42, width, height), fill=(10, 12, 16), outline=(70, 80, 90))
    buf = io.BytesIO()
    im.save(buf, format="JPEG", quality=quality)
    return buf.getvalue()


def render_mfd_jpeg(tick: int, width: int, height: int, quality: int) -> bytes:
    im = Image.new("RGB", (width, height), (14, 18, 22))
    d = ImageDraw.Draw(im)
    # Moving map background + range ring + EIS strip
    d.rectangle((0, 0, 175, height - 42), fill=(18, 22, 26), outline=(90, 100, 110), width=2)
    d.rectangle((175, 0, width, height - 42), fill=(26, 48, 34))
    cx, cy = (175 + width) // 2, (height - 42) // 2
    for r in (90, 180, 270):
        d.ellipse((cx - r, cy - r, cx + r, cy + r), outline=(170, 210, 180), width=2)
    ang = tick * 0.06
    tx = cx + int(140 * math.cos(ang))
    ty = cy + int(140 * math.sin(ang))
    d.line([(cx, cy), (tx, ty)], fill=(255, 0, 255), width=3)
    d.text((200, 24), f"G1000 MFD MOCK | KRNM MAP | FRAME {tick:05d}", fill=(0, 220, 255))
    d.rectangle((0, height - 42, width, height), fill=(10, 12, 16), outline=(70, 80, 90))
    buf = io.BytesIO()
    im.save(buf, format="JPEG", quality=quality)
    return buf.getvalue()


class MockStreamServer:
    def __init__(self, name: str, host: str, port: int, renderer, fps: int, width: int, height: int, quality: int, pause_after: int = 0, pause_sec: float = 0.0):
        self.name = name
        self.host = host
        self.port = port
        self.renderer = renderer
        self.fps = fps
        self.width = width
        self.height = height
        self.quality = quality
        self.pause_after = pause_after
        self.pause_sec = pause_sec
        self.running = True
        self.srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind((host, port))
        self.srv.listen(2)
        self.srv.settimeout(0.5)
        self.actual_port = self.srv.getsockname()[1]
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def _run(self):
        tick = 0
        while self.running:
            try:
                client, addr = self.srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break

            client.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            print(f"[{self.name}] Client connected from {addr}")
            interval = 1.0 / max(1, self.fps)
            try:
                while self.running:
                    if self.pause_after > 0 and tick == self.pause_after:
                        # Simulate X-Plane paused/menu: send heartbeats only
                        end_pause = time.monotonic() + self.pause_sec
                        while self.running and time.monotonic() < end_pause:
                            client.sendall(MAGIC + struct.pack("!I", 0))
                            time.sleep(0.5)
                    jpg = self.renderer(tick, self.width, self.height, self.quality)
                    pkt = MAGIC + struct.pack("!I", len(jpg)) + jpg
                    client.sendall(pkt)
                    tick += 1
                    time.sleep(interval)
            except Exception:
                pass
            finally:
                try:
                    client.close()
                except Exception:
                    pass
                print(f"[{self.name}] Client disconnected")

    def stop(self):
        self.running = False
        try:
            self.srv.close()
        except Exception:
            pass
        self.thread.join(timeout=2.0)


def main():
    ap = argparse.ArgumentParser(description="Mock X-Plane 12 G1000Streamer Server")
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--pfd-port", type=int, default=5001)
    ap.add_argument("--mfd-port", type=int, default=5002)
    ap.add_argument("--fps", type=int, default=25)
    ap.add_argument("--width", type=int, default=1024)
    ap.add_argument("--height", type=int, default=768)
    ap.add_argument("--quality", type=int, default=80)
    args = ap.parse_args()

    pfd = MockStreamServer("PFD", args.bind, args.pfd_port, render_pfd_jpeg, args.fps, args.width, args.height, args.quality)
    mfd = MockStreamServer("MFD", args.bind, args.mfd_port, render_mfd_jpeg, args.fps, args.width, args.height, args.quality)
    print(f"Mock G1000Streamer listening on PFD:{pfd.actual_port} MFD:{mfd.actual_port}. Press Ctrl+C to stop.")
    try:
        while True:
            time.sleep(1.0)
    except KeyboardInterrupt:
        pass
    finally:
        pfd.stop()
        mfd.stop()


if __name__ == "__main__":
    main()
