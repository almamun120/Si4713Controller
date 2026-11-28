#!/usr/bin/env python3
"""
vlc_rds_network_bridge.py

Network version of vlc_rds_bridge.py.

The Arduino/Si4713 board runs its OWN HTTP server (via its WiFi
module), exposing:
    GET /set?station=<text>&radio=<text>
    GET /station?station=<text>
    GET /radio?radio=<text>

This script does NOT run a server. It's a client: it polls VLC's HTTP
interface for the currently playing track (same logic as the serial
version) and, whenever the now-playing text changes, sends a GET
request straight to the Arduino's own /radio endpoint with the new
text - replacing whatever placeholder text ("Hello", etc.) was there
before.

Requirements:
    pip install requests

Usage:
    python vlc_rds_network_bridge.py --arduino-host 192.168.1.50 --arduino-port 8000 --vlc-password yourpw

    # Arduino and VLC on the same machine (Arduino WiFi module reachable
    # at localhost, e.g. via port forwarding, or during bench testing):
    python vlc_rds_network_bridge.py --arduino-host localhost --arduino-port 8000 --vlc-password 1234
"""

import argparse
import sys
import time

import requests

# RDS text (RT) field: 32 chars max, per the firmware's settings.rdsText[33].
RDS_TEXT_MAX = 32


def truncate(text: str, max_len: int) -> str:
    if len(text) <= max_len:
        return text
    return text[: max_len - 1] + "\u2026"


def build_now_playing_text(vlc_status: dict) -> str:
    """Same extraction logic as the serial bridge: prefer VLC's
    'now_playing' meta (common for internet radio streams), then
    artist+title, then title alone, then filename."""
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

    return meta.get("filename", "").strip() or "No track info"


def fetch_vlc_status(host: str, port: int, password: str) -> dict:
    url = f"http://{host}:{port}/requests/status.json"
    resp = requests.get(url, auth=("", password), timeout=3)
    resp.raise_for_status()
    return resp.json()


def send_radio_text(arduino_base_url: str, text: str, timeout: float) -> None:
    clean = truncate(text.replace("\n", " ").replace("\r", " ").strip(), RDS_TEXT_MAX)
    resp = requests.get(f"{arduino_base_url}/radio", params={"radio": clean}, timeout=timeout)
    resp.raise_for_status()
    print(f"  -> sent to Arduino: {clean!r} (HTTP {resp.status_code})")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--arduino-host", required=True, help="IP/hostname of the Arduino's WiFi module")
    ap.add_argument("--arduino-port", type=int, default=8000, help="Port the Arduino's HTTP server listens on (default 8000)")
    ap.add_argument("--arduino-timeout", type=float, default=3.0, help="Seconds to wait for the Arduino to respond")
    ap.add_argument("--vlc-host", default="localhost")
    ap.add_argument("--vlc-port", type=int, default=8080)
    ap.add_argument("--vlc-password", required=True)
    ap.add_argument("--poll-interval", type=float, default=2.0, help="Seconds between VLC polls")
    args = ap.parse_args()

    arduino_base_url = f"http://{args.arduino_host}:{args.arduino_port}"

    last_sent_text = None
    last_vlc_ok = True
    last_arduino_ok = True

    print(f"Polling VLC at http://{args.vlc_host}:{args.vlc_port} every {args.poll_interval}s.")
    print(f"Forwarding now-playing text to {arduino_base_url}/radio")

    try:
        while True:
            try:
                status = fetch_vlc_status(args.vlc_host, args.vlc_port, args.vlc_password)
                if not last_vlc_ok:
                    print("VLC connection restored.")
                    last_vlc_ok = True

                state = status.get("state", "stopped")
                text = build_now_playing_text(status) if state == "playing" else " "

                if text != last_sent_text:
                    try:
                        send_radio_text(arduino_base_url, text, args.arduino_timeout)
                        last_sent_text = text
                        if not last_arduino_ok:
                            print("Arduino connection restored.")
                            last_arduino_ok = True
                    except requests.exceptions.RequestException as e:
                        if last_arduino_ok:
                            print(f"  [WARN] Can't reach Arduino at {arduino_base_url} ({e})")
                            last_arduino_ok = False
                        # Don't update last_sent_text - retry on next poll.

            except requests.exceptions.RequestException as e:
                if last_vlc_ok:
                    print(f"  [WARN] Can't reach VLC ({e}) - is it running with the Web interface enabled?")
                    last_vlc_ok = False
                # Keep last_sent_text as-is so we don't spam the Arduino
                # once VLC comes back with the same track still playing.

            time.sleep(args.poll_interval)

    except KeyboardInterrupt:
        print("\nStopping.")


if __name__ == "__main__":
    sys.exit(main())