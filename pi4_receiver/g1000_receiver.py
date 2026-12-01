#!/usr/bin/env python3
"""G1000 Dual-Display Receiver for Raspberry Pi 4 (RealSimGear 1024x768 x 2).

Connects over TCP to the X-Plane 12 G1000Streamer plugin and renders the PFD
and/or MFD streams across dual HDMI displays. Supports:
  - X11 extended 2048x768 borderless mode (--mode both)
  - Wayland / Raspberry Pi OS Bookworm+ per-display fullscreen (--mode pfd / --mode mfd --display N --fullscreen)
  - Heartbeat packets ("G100" + length 0) so X-Plane pauses don't flicker or disconnect
  - Background-thread JPEG decoding (via Pillow when available) to keep the UI loop smooth

Licensed under the Apache License, Version 2.0.
"""

import argparse
import io
import logging
import os
import socket
import struct
import threading
import time

try:
    from PIL import Image
    HAS_PIL = True
except ImportError:
    HAS_PIL = False

MAGIC = b"G100"
LOG = logging.getLogger("g1000_receiver")


class StreamReceiver:
    """Thread-safe TCP stream client for a single G1000 display channel."""

    def __init__(self, name: str, host: str, port: int, rx_timeout: float = 5.0, decode_in_thread: bool = True):
        self.name = name
        self.host = host
        self.port = port
        self.rx_timeout = rx_timeout
        self.decode_in_thread = decode_in_thread and HAS_PIL

        self.lock = threading.Lock()
        self._latest_frame = None  # tuple: ("rgb", bytes, w, h) or ("jpeg", bytes, 0, 0)
        self.connected = False
        self.fps = 0.0
        self.frames_received = 0
        self.heartbeats_received = 0
        self.last_error = ""
        self.running = True

        self._sock = None
        self._thread = threading.Thread(target=self._run, name=f"rx-{name}", daemon=True)
        self._thread.start()

    def _recv_exact(self, sock: socket.socket, n: int) -> bytes:
        buf = bytearray(n)
        view = memoryview(buf)
        received = 0
        while received < n:
            chunk = sock.recv_into(view[received:], n - received)
            if chunk == 0:
                raise ConnectionError("Peer closed connection")
            received += chunk
        return bytes(buf)

    def _run(self):
        last_err_log = 0.0
        while self.running:
            sock = None
            try:
                sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                sock.settimeout(4.0)
                sock.connect((self.host, self.port))
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                sock.settimeout(self.rx_timeout)
                with self.lock:
                    self._sock = sock
                self.connected = True
                self.last_error = ""
                LOG.info("%s connected to %s:%d", self.name, self.host, self.port)

                frame_count = 0
                fps_timer = time.monotonic()

                while self.running:
                    header = self._recv_exact(sock, 8)
                    if header[:4] != MAGIC:
                        raise ValueError(f"Bad frame magic: {header[:4]!r}")
                    (length,) = struct.unpack("!I", header[4:8])

                    if length == 0:
                        # Idle heartbeat packet from plugin (paused/menu/non-G1000 aircraft)
                        self.heartbeats_received += 1
                        continue

                    if length > 5_000_000:
                        raise ValueError(f"Invalid frame size: {length}")

                    jpeg_data = self._recv_exact(sock, length)
                    if self.decode_in_thread:
                        with Image.open(io.BytesIO(jpeg_data)) as im:
                            rgb_im = im.convert("RGB")
                            payload = ("rgb", rgb_im.tobytes(), rgb_im.width, rgb_im.height)
                    else:
                        payload = ("jpeg", jpeg_data, 0, 0)

                    with self.lock:
                        self._latest_frame = payload

                    self.frames_received += 1
                    frame_count += 1
                    now = time.monotonic()
                    if now - fps_timer >= 1.0:
                        self.fps = frame_count / (now - fps_timer)
                        frame_count = 0
                        fps_timer = now

            except Exception as exc:
                self.connected = False
                self.fps = 0.0
                self.last_error = str(exc)
                now = time.monotonic()
                if self.running and now - last_err_log >= 5.0:
                    LOG.warning("%s disconnected (%s:%d): %s", self.name, self.host, self.port, exc)
                    last_err_log = now
                with self.lock:
                    self._sock = None
                if sock:
                    try:
                        sock.close()
                    except Exception:
                        pass
                if self.running:
                    time.sleep(1.5)

    def pop_frame(self):
        with self.lock:
            frame = self._latest_frame
            self._latest_frame = None
            return frame

    def stop(self):
        self.running = False
        with self.lock:
            s = self._sock
            self._sock = None
        if s is not None:
            try:
                s.shutdown(socket.SHUT_RDWR)
            except Exception:
                pass
            try:
                s.close()
            except Exception:
                pass
        self._thread.join(timeout=2.0)


def draw_waiting(pygame, surface, font, title: str, host: str, port: int, x_offset: int, w: int, h: int):
    rect = pygame.Rect(x_offset, 0, w, h)
    pygame.draw.rect(surface, (10, 12, 16), rect)
    pygame.draw.rect(surface, (40, 50, 65), rect, 2)

    t1 = font.render(f"{title} - WAITING FOR X-PLANE 12", True, (0, 210, 255))
    t2 = font.render(f"Target: {host}:{port}", True, (160, 175, 190))
    surface.blit(t1, (x_offset + (w - t1.get_width()) // 2, h // 2 - 24))
    surface.blit(t2, (x_offset + (w - t2.get_width()) // 2, h // 2 + 12))


def main():
    parser = argparse.ArgumentParser(description="X-Plane 12 G1000 Dual-Display Receiver")
    parser.add_argument("--host", required=True, help="IP address of the X-Plane 12 PC")
    parser.add_argument("--pfd-port", type=int, default=5001, help="TCP port for PFD (default: 5001)")
    parser.add_argument("--mfd-port", type=int, default=5002, help="TCP port for MFD (default: 5002)")
    parser.add_argument("--mode", choices=["both", "pfd", "mfd"], default="both",
                        help="Display both side-by-side (2048x768) or single stream (1024x768)")
    parser.add_argument("--display", type=int, default=0, help="SDL display index for single-screen/fullscreen mode")
    parser.add_argument("--fullscreen", action="store_true", help="Use fullscreen on target display")
    parser.add_argument("--width", type=int, default=1024, help="Single display width (default: 1024)")
    parser.add_argument("--height", type=int, default=768, help="Single display height (default: 768)")
    parser.add_argument("--rx-timeout", type=float, default=5.0, help="Socket read timeout in seconds (default: 5.0)")
    parser.add_argument("--swap", action="store_true", help="Swap PFD and MFD left/right displays in --mode both")
    parser.add_argument("--show-fps", action="store_true", help="Overlay live FPS counter")
    parser.add_argument("--verbose", action="store_true", help="Enable debug logging")
    args = parser.parse_args()

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s [%(levelname)s] %(message)s",
    )

    import pygame

    if args.mode == "both":
        os.environ.setdefault("SDL_VIDEO_WINDOW_POS", "0,0")
        total_w = args.width * 2
    else:
        total_w = args.width
    total_h = args.height

    pygame.init()
    pygame.mouse.set_visible(False)

    flags = pygame.FULLSCREEN if args.fullscreen else pygame.NOFRAME
    try:
        screen = pygame.display.set_mode((total_w, total_h), flags, display=args.display)
    except TypeError:
        screen = pygame.display.set_mode((total_w, total_h), flags)
    pygame.display.set_caption(f"G1000 Display ({args.mode.upper()})")

    font = pygame.font.SysFont("monospace", 20, bold=True)
    fps_font = pygame.font.SysFont("monospace", 16, bold=True)

    channels = []
    if args.mode in ("both", "pfd"):
        pfd = StreamReceiver("G1000 PFD", args.host, args.pfd_port, rx_timeout=args.rx_timeout)
        x_off = (args.width if (args.mode == "both" and args.swap) else 0)
        channels.append((pfd, x_off))
    if args.mode in ("both", "mfd"):
        mfd = StreamReceiver("G1000 MFD", args.host, args.mfd_port, rx_timeout=args.rx_timeout)
        x_off = (0 if (args.mode == "both" and args.swap) else (args.width if args.mode == "both" else 0))
        channels.append((mfd, x_off))

    drawn_waiting = {stream.name: False for stream, _ in channels}
    clock = pygame.time.Clock()
    running = True

    while running:
        for event in pygame.event.get():
            if event.type == pygame.QUIT:
                running = False
            elif event.type == pygame.KEYDOWN and event.key in (pygame.K_ESCAPE, pygame.K_q):
                running = False

        dirty = False

        for stream, x_off in channels:
            frame = stream.pop_frame()
            if frame is not None:
                try:
                    kind, data, fw, fh = frame
                    if kind == "rgb":
                        img = pygame.image.frombuffer(data, (fw, fh), "RGB").convert()
                    else:
                        img = pygame.image.load(io.BytesIO(data), "frame.jpg").convert()
                    if img.get_width() != args.width or img.get_height() != args.height:
                        img = pygame.transform.smoothscale(img, (args.width, args.height))
                    screen.blit(img, (x_off, 0))
                    if args.show_fps:
                        badge = fps_font.render(f"{stream.name}: {stream.fps:.1f} FPS", True, (0, 255, 100), (0, 0, 0))
                        screen.blit(badge, (x_off + 8, 8))
                    drawn_waiting[stream.name] = False
                    dirty = True
                except Exception as exc:
                    LOG.warning("%s display decode failed: %s", stream.name, exc)
            elif not stream.connected and not drawn_waiting[stream.name]:
                draw_waiting(pygame, screen, font, stream.name, args.host, stream.port, x_off, args.width, args.height)
                drawn_waiting[stream.name] = True
                dirty = True

        if dirty:
            pygame.display.flip()

        clock.tick(60)

    for stream, _ in channels:
        stream.stop()
    pygame.quit()


if __name__ == "__main__":
    main()
