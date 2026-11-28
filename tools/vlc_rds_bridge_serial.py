#!/usr/bin/env python3
"""
vlc_rds_bridge.py

Polls VLC's HTTP interface for the currently playing track's metadata
and forwards it to the Arduino Si4713 FM transmitter firmware as RDS
text, over serial, using the same "SET RDSTEXT <text>" line protocol
the firmware's other serial commands already use.

Requirements:
    pip install requests pyserial

VLC setup (one-time):
    Tools > Preferences > Show settings: All > Interface > Main
    interfaces > check "Web". Then Interface > Main interfaces > Lua >
    set an HTTP Password. Restart VLC.

    (Or launch VLC with: vlc --extraintf http --http-password yourpw)

Usage:
    python vlc_rds_bridge.py --port COM5 --vlc-password yourpw
    python vlc_rds_bridge.py --port /dev/ttyACM0 --vlc-password yourpw

The Arduino side rate-limits actual RDS transmission to once per 3s
(see the firmware's RDS text queue), so this script can poll VLC as
often as it likes without worrying about overwhelming the receiver -
it only sends a new SET RDSTEXT when the track metadata actually
changes, and the firmware handles the rest.
"""

import argparse
import sys
import time

import requests
import serial

# RDS text field is 32 chars max (see firmware's settings.rdsText[33]).
RDS_TEXT_MAX = 32


def build_now_playing_text(vlc_status: dict) -> str:
    """Extract a display string from a VLC status.json response.

    Prefers VLC's 'now_playing' meta field (common for internet radio
    streams that embed their own "Artist - Title" string), then falls
    back to combining artist+title tags, then just the title, then the
    raw filename as a last resort.
    """
    info = vlc_status.get("information", {})
    meta = info.get("category", {}).get("meta", {})

    now_playing = meta.get("now_playing")
    if now_playing:
        return now_playing.strip()

    artist = meta.get("artist", "").strip()
    title = meta.get("title", "").strip()
    if artist and title:
        return f"{artist} - {title}"
    if title:
        return title

    filename = meta.get("filename", "").strip()
    return filename or "No track info"


def fetch_vlc_status(host: str, port: int, password: str) -> dict:
    url = f"http://{host}:{port}/requests/status.json"
    resp = requests.get(url, auth=("", password), timeout=3)
    resp.raise_for_status()
    return resp.json()


def truncate_for_rds(text: str) -> str:
    if len(text) <= RDS_TEXT_MAX:
        return text
    return text[: RDS_TEXT_MAX - 1] + "\u2026"  # ellipsis to signal truncation
    # Note: the ellipsis char itself may not render on all RDS receivers'
    # fonts - swap the line above for `return text[:RDS_TEXT_MAX]` if you
    # want a hard cut instead.


def send_rds_text(ser: serial.Serial, text: str) -> None:
    # Strip anything that would break the line-based protocol.
    clean = text.replace("\n", " ").replace("\r", " ").strip()
    clean = truncate_for_rds(clean)
    line = f"SET RDSTEXT {clean}\n"
    ser.write(line.encode("utf-8", errors="ignore"))
    print(f"  -> sent: {clean!r}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--port", required=True, help="Serial port, e.g. COM5 or /dev/ttyACM0")
    ap.add_argument("--baud", type=int, default=9600, help="Must match Serial.begin() in the firmware (default 9600)")
    ap.add_argument("--vlc-host", default="localhost")
    ap.add_argument("--vlc-port", type=int, default=8080)
    ap.add_argument("--vlc-password", required=True)
    ap.add_argument("--poll-interval", type=float, default=2.0, help="Seconds between VLC polls")
    args = ap.parse_args()

    print(f"Opening serial port {args.port} @ {args.baud} baud...")
    ser = serial.Serial(args.port, args.baud, timeout=1)
    # Opening the serial port toggles DTR on most boards, which resets
    # the Uno - give the firmware a moment to finish setup() before we
    # start writing to it, or the first command can get lost.
    time.sleep(2.5)
    print("Serial port ready.")

    last_sent_text = None
    last_vlc_ok = True

    print(f"Polling VLC at http://{args.vlc_host}:{args.vlc_port} every {args.poll_interval}s. Ctrl+C to stop.")

    try:
        while True:
            try:
                status = fetch_vlc_status(args.vlc_host, args.vlc_port, args.vlc_password)
                if not last_vlc_ok:
                    print("VLC connection restored.")
                    last_vlc_ok = True

                state = status.get("state", "stopped")
                if state == "playing":
                    text = build_now_playing_text(status)
                else:
                    text = "" # nothing playing - send a blank RDS text

                if text != last_sent_text:
                    if text:
                        send_rds_text(ser, text)
                    else:
                        # VLC paused/stopped - clear the RDS text field
                        # rather than leaving stale song info displayed.
                        send_rds_text(ser, " ")
                    last_sent_text = text

            except requests.exceptions.RequestException as e:
                if last_vlc_ok:
                    print(f"  [WARN] Can't reach VLC ({e}) - is it running with the Web interface enabled?")
                    last_vlc_ok = False
                # Don't touch last_sent_text here, so the LCD/RDS just
                # keeps showing the last known track until VLC comes back.

            time.sleep(args.poll_interval)

    except KeyboardInterrupt:
        print("\nStopping.")
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
