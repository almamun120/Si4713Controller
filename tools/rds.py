#!/usr/bin/env python3
# ============================================================
# rds_http_server.py
# ------------------------------------------------------------
# Small HTTP GET server that sits between a browser/curl/GUI and
# the IR-Controlled Si4713 RDS Transmitter sketch over serial.
#
# It talks the sketch's existing line-based serial protocol:
#   SET RDSSTATION <text>   (<=8 chars, sent immediately)
#   SET RDSTEXT <text>      (<=32 chars, queued by the sketch and
#                             flushed at most once every 3s)
#
# What THIS script adds on top of that protocol:
#   - A plain HTTP GET API so you can set the station name and/or
#     message from a browser, curl, or any HTTP client instead of
#     opening a serial terminal.
#   - Automatic splitting of messages longer than 32 characters
#     into <=32-char chunks (breaking on word boundaries where
#     possible), which are then cycled through automatically,
#     one chunk every 3.5 seconds, forever, until the message is
#     changed again. The sketch itself only ever sees plain
#     "SET RDSTEXT <chunk>" commands - it has no idea a long
#     message is being rotated behind the scenes.
#
# You can change the station name only, the message only, or both
# in the same request - whichever query parameters you include are
# the ones that get updated; anything you omit is left as-is.
#
# ------------------------------------------------------------
# USAGE
# ------------------------------------------------------------
#   pip install pyserial
#   python3 rds_http_server.py --serial-port COM3
#   python3 rds_http_server.py --serial-port /dev/ttyUSB0 --baud 9600 --http-port 8000
#
# Then, e.g.:
#   http://localhost:8000/set?station=MYRADIO
#   http://localhost:8000/set?message=Hello+from+the+web+control+panel
#   http://localhost:8000/set?station=MYRADIO&message=Now+playing:+a+really+long+song+title+that+needs+scrolling
#   http://localhost:8000/status
#
# ------------------------------------------------------------
# NOTES / ASSUMPTIONS
# ------------------------------------------------------------
#   - Station name (RDS PS) is hardware-limited to 8 characters;
#     anything longer is truncated (with a warning) rather than
#     rejected outright, since the chip/sketch can't display more
#     anyway.
#   - The cycle interval (3.5s) is kept slightly above the sketch's
#     own RDS_TEXT_MIN_INTERVAL_MS (3.0s), so a chunk sent here
#     always clears the sketch's internal rate limit with a bit of
#     margin instead of racing it exactly at 3.0s.
#   - Only one serial write happens at a time (protected by a
#     lock), since both the HTTP handler thread(s) and the
#     background cycling thread can want to write.
# ============================================================

import argparse
import sys
import textwrap
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs
import json

try:
    import serial
except ImportError:
    print("This script requires pyserial. Install it with: pip install pyserial")
    sys.exit(1)

MAX_STATION_LEN = 8     # RDS PS field width (hardware limit)
MAX_CHUNK_LEN = 32      # sketch's RDSTEXT buffer width (settings.rdsText)

# Floor for the cycle interval: the sketch itself won't flush a new
# RDSTEXT value to the chip more often than this (RDS_TEXT_MIN_INTERVAL_MS),
# so anything below it would just get silently coalesced/dropped by the
# sketch's own queue.
MIN_CYCLE_INTERVAL_S = 3.0

# Default cycle interval. NOTE: this needs to be a fair bit more than the
# sketch's 3.0s floor above - that floor only guarantees the sketch is
# WILLING to push a new buffer to the chip, it says nothing about how
# long a receiver needs to fully decode a RadioText message over the air.
# RDS RadioText is transmitted at a slow bit rate; a receiver typically
# needs several seconds of uninterrupted transmission to fully assemble
# one message before it will display it. Switching the buffer faster
# than that means the receiver keeps getting interrupted mid-decode and
# can appear to "get stuck" on whichever (usually shorter) chunk it last
# managed to fully receive. 8s/chunk is a safer default for reliable
# display; tune with --cycle-interval if needed.
DEFAULT_CYCLE_INTERVAL_S = 8.0


class RDSController:
    """
    Owns the serial connection and the current station/message state,
    and runs the background thread that cycles long messages.
    """

    def __init__(self, port, baud, cycle_interval=DEFAULT_CYCLE_INTERVAL_S):
        self.port_name = port
        self.baud = baud
        self.ser = None
        self.lock = threading.Lock()   # guards serial writes + state below

        if cycle_interval < MIN_CYCLE_INTERVAL_S:
            print(
                f"[WARN] --cycle-interval {cycle_interval}s is below the sketch's own "
                f"{MIN_CYCLE_INTERVAL_S}s rate limit; raising it to {MIN_CYCLE_INTERVAL_S}s"
            )
            cycle_interval = MIN_CYCLE_INTERVAL_S
        self.cycle_interval = cycle_interval

        self.station = ""
        self.message_full = ""
        self.chunks = [""]
        self.chunk_index = 0
        self.last_send_ts = 0.0

        self._connect()

        self._stop_event = threading.Event()
        self._thread = threading.Thread(target=self._cycle_loop, daemon=True)
        self._thread.start()

    # --------------------------------------------------------
    def _connect(self):
        try:
            self.ser = serial.Serial(self.port_name, self.baud, timeout=1)
            # Most Arduino boards reset on DTR toggle when the serial
            # port opens - give the sketch a moment to finish booting
            # before we start sending it commands.
            time.sleep(2.0)
            print(f"[SERIAL] Connected to {self.port_name} @ {self.baud} baud")
        except serial.SerialException as e:
            print(f"[SERIAL] ERROR: could not open {self.port_name}: {e}")
            sys.exit(1)

    def _write_line(self, text):
        """Thread-safe raw serial write of a single protocol line."""
        line = (text + "\n").encode("ascii", errors="ignore")
        with self.lock:
            try:
                self.ser.write(line)
                self.ser.flush()
            except serial.SerialException as e:
                print(f"[SERIAL] write failed: {e}")
        print(f"[SEND] {text}")

    # --------------------------------------------------------
    def set_station(self, name):
        name = name.strip()
        if len(name) > MAX_STATION_LEN:
            print(f"[WARN] station name '{name}' > {MAX_STATION_LEN} chars, truncating")
            name = name[:MAX_STATION_LEN]
        with self.lock:
            self.station = name
        self._write_line(f"SET RDSSTATION {name}")

    def set_message(self, message):
        """
        Splits `message` into <=32-char chunks (breaking on word
        boundaries where possible) and resets the rotation so the
        first chunk goes out immediately; the background thread
        takes over from there.
        """
        message = message.strip()
        if len(message) <= MAX_CHUNK_LEN:
            chunks = [message] if message else [""]
        else:
            chunks = textwrap.wrap(
                message,
                width=MAX_CHUNK_LEN,
                break_long_words=False,   # don't chop a word mid-way
                break_on_hyphens=False,
            )
            # A single word longer than 32 chars can't be avoided -
            # hard-truncate just that piece so it still fits the
            # sketch's buffer instead of getting silently dropped.
            chunks = [c[:MAX_CHUNK_LEN] for c in chunks] or [""]

        with self.lock:
            self.message_full = message
            self.chunks = chunks
            self.chunk_index = 0

        # Send the first chunk right away rather than waiting up to
        # self.cycle_interval for the background loop's next tick.
        self._write_line(f"SET RDSTEXT {chunks[0]}")
        with self.lock:
            self.last_send_ts = time.monotonic()

    # --------------------------------------------------------
    def _cycle_loop(self):
        """
        Background loop: if the current message needed more than one
        chunk, advance to the next chunk every self.cycle_interval and
        send it, wrapping around forever until set_message() resets
        things. Single-chunk messages are left alone (already sent
        once by set_message()).
        """
        while not self._stop_event.is_set():
            time.sleep(0.1)
            with self.lock:
                if len(self.chunks) <= 1:
                    continue
                elapsed = time.monotonic() - self.last_send_ts
                if elapsed < self.cycle_interval:
                    continue
                self.chunk_index = (self.chunk_index + 1) % len(self.chunks)
                next_chunk = self.chunks[self.chunk_index]
                self.last_send_ts = time.monotonic()
            self._write_line(f"SET RDSTEXT {next_chunk}")

    # --------------------------------------------------------
    def status(self):
        with self.lock:
            return {
                "station": self.station,
                "message_full": self.message_full,
                "chunks": self.chunks,
                "chunk_count": len(self.chunks),
                "current_chunk_index": self.chunk_index,
                "current_chunk": self.chunks[self.chunk_index],
                "cycle_interval_s": self.cycle_interval,
                "serial_port": self.port_name,
                "baud": self.baud,
            }

    def close(self):
        self._stop_event.set()
        self._thread.join(timeout=2)
        if self.ser:
            self.ser.close()


# ============================================================
# HTTP layer
# ============================================================
class RDSRequestHandler(BaseHTTPRequestHandler):
    # Silence default per-request stdout logging noise; keep our own.
    def log_message(self, fmt, *args):
        pass

    def _send_json(self, obj, code=200):
        body = json.dumps(obj, indent=2).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        # Allow browser pages on other origins (e.g. a console script
        # running on youtube.com) to call this local server directly.
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(body)

    def do_OPTIONS(self):
        # CORS preflight support, in case a future client sends custom
        # headers and triggers one. Plain GETs from the console script
        # below don't need this, but it's harmless to have.
        self.send_response(204)
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "GET, OPTIONS")
        self.end_headers()

    def do_GET(self):
        controller = self.server.rds_controller
        parsed = urlparse(self.path)
        params = parse_qs(parsed.query)

        if parsed.path == "/set":
            station = params.get("station", [None])[0]
            message = params.get("message", [None])[0]

            if station is None and message is None:
                self._send_json(
                    {"error": "provide 'station' and/or 'message' query params"},
                    code=400,
                )
                return

            if station is not None:
                controller.set_station(station)
            if message is not None:
                controller.set_message(message)

            self._send_json({"ok": True, "status": controller.status()})

        elif parsed.path == "/status":
            self._send_json(controller.status())

        elif parsed.path == "/":
            self._send_json(
                {
                    "endpoints": {
                        "/set?station=NAME": "set RDS station name (<=8 chars)",
                        "/set?message=TEXT": "set RDS message (auto-split/cycled if >32 chars)",
                        "/set?station=NAME&message=TEXT": "set both at once",
                        "/status": "current station/message/cycle state",
                    }
                }
            )
        else:
            self._send_json({"error": "not found"}, code=404)


def main():
    parser = argparse.ArgumentParser(
        description="HTTP GET server to control RDS station name/message over serial."
    )
    parser.add_argument(
        "--http-port", type=int, default=8000, help="HTTP server port (default: 8000)"
    )
    parser.add_argument(
        "--serial-port",
        required=True,
        help="Serial device the Arduino is on, e.g. COM3 or /dev/ttyUSB0",
    )
    parser.add_argument(
        "--baud", type=int, default=9600, help="Serial baud rate (default: 9600, matches the sketch)"
    )
    parser.add_argument(
        "--cycle-interval",
        type=float,
        default=DEFAULT_CYCLE_INTERVAL_S,
        help=(
            f"Seconds between message chunk switches for messages >{MAX_CHUNK_LEN} "
            f"chars (default: {DEFAULT_CYCLE_INTERVAL_S}s). Must be >= "
            f"{MIN_CYCLE_INTERVAL_S}s (the sketch's own rate limit). If a chunk "
            f"seems 'stuck' on the receiver, try raising this - the receiver "
            f"needs uninterrupted time to fully decode a RadioText message."
        ),
    )
    args = parser.parse_args()

    controller = RDSController(args.serial_port, args.baud, cycle_interval=args.cycle_interval)

    server = ThreadingHTTPServer(("0.0.0.0", args.http_port), RDSRequestHandler)
    server.rds_controller = controller

    print(f"[HTTP] Listening on http://0.0.0.0:{args.http_port}")
    print("  GET /set?station=NAME&message=TEXT")
    print("  GET /status")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down...")
    finally:
        controller.close()
        server.server_close()


if __name__ == "__main__":
    main()
