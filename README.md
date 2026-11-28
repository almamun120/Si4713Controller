# Si4713Controller

Si4713 FM transmitter with RDS: IR-controlled Arduino firmware, Windows GUI (with HTTP API), and VLC/YouTube now-playing -> RDS tools.

## Layout
| Path | What |
|---|---|
| `Si4713Controller.slnx`, `Si4713Controller/` | WPF app source (.NET Framework 4.8) |
| `firmware/Si4713Controller_Firmware` | Arduino sketch (Si4713 on I2C 0x63, RST on pin 5) |
| `tools/` | `rds.py`, `vlc_rds_bridge_serial.py`, `vlc_rds_network_bridge.py`, `youtube_rds_watcher.js`, `ReadMe.txt` |

> The Si4713 is 3.3V-only: use a divider on RST from a 5V Arduino. Check local regulations before transmitting.

## CI / Release
`.github/workflows/build.yml` builds the Windows app with MSBuild (NuGet restore first), compiles the firmware for Uno and Nano, syntax-checks `tools/` and on a tag like `v1.0.0` publishes a GitHub Release with the zipped app and the `.hex` files.
