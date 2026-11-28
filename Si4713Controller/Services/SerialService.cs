using System;
using System.Globalization;
using System.IO.Ports;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace Si4713Controller.Services
{
    public class SerialService : IDisposable
    {
        private SerialPort _port;
        private CancellationTokenSource _cts;
        private Task _readTask;
        private readonly StringBuilder _lineBuffer = new StringBuilder();

        // Heartbeat / liveness tracking. Just checking _port.IsOpen isn't
        // enough - the OS-level COM port can stay "open" even while the
        // firmware on the other end is unresponsive (mid-reboot, or a
        // chip that ACKs on I2C but has otherwise stopped doing anything
        // useful). WriteLine() succeeding only means the bytes made it
        // into the USB buffer, not that the firmware read/acted on them.
        // So: periodically ask for a STATE snapshot, and if none arrives
        // within the timeout, treat the link as dead and tell the UI.
        private System.Timers.Timer _heartbeatTimer;
        private DateTime _lastStateReceivedUtc = DateTime.MinValue;
        private static readonly TimeSpan HeartbeatInterval = TimeSpan.FromSeconds(4);
        private static readonly TimeSpan HeartbeatTimeout = TimeSpan.FromSeconds(9);

        public event EventHandler<string> StateReceived;
        public event EventHandler<string> ErrorReceived;
        public event EventHandler<string> LogReceived;
        public event EventHandler ConnectionLost;
        // Fires when the link is technically open but the firmware has
        // stopped answering GET requests - the "shows connected but
        // nothing works" case. UI should prompt the user to reconnect
        // (or, if the new firmware's own watchdog recovery is mid-reboot,
        // to just wait a bit and it may resolve on its own).
        public event EventHandler DeviceUnresponsive;

        public bool IsConnected => _port != null && _port.IsOpen;

        public string[] GetAvailablePorts()
        {
            return SerialPort.GetPortNames();
        }

        public async Task<bool> ConnectAsync(string portName, int baudRate = 9600)
        {
            try
            {
                Disconnect();

                _port = new SerialPort(portName, baudRate, Parity.None, 8, StopBits.One)
                {
                    ReadTimeout = 500,
                    WriteTimeout = 500,
                    Encoding = Encoding.ASCII,
                    NewLine = "\n"
                };

                _port.Open();

                _cts = new CancellationTokenSource();
                _readTask = Task.Run(() => ReadLoop(_cts.Token));

                // Give the Arduino time to reset/initialize after the port opens,
                // then ask for a full snapshot.
                await Task.Delay(100);
                _lastStateReceivedUtc = DateTime.UtcNow; // don't false-trigger before the first real reply
                await SendCommandAsync("GET");

                StartHeartbeat();

                return true;
            }
            catch (Exception ex)
            {
                LogReceived?.Invoke(this, $"Connection failed: {ex.Message}");
                return false;
            }
        }

        public void Disconnect()
        {
            StopHeartbeat();

            if (_cts != null)
            {
                _cts.Cancel();
                if (_readTask != null)
                {
                    _readTask.Wait(1000);
                }
            }

            if (_port != null && _port.IsOpen)
            {
                _port.Close();
            }

            if (_port != null)
            {
                _port.Dispose();
                _port = null;
            }

            if (_cts != null)
            {
                _cts.Dispose();
                _cts = null;
            }

            _readTask = null;
        }

        private void StartHeartbeat()
        {
            StopHeartbeat();
            _heartbeatTimer = new System.Timers.Timer(HeartbeatInterval.TotalMilliseconds) { AutoReset = true };
            _heartbeatTimer.Elapsed += async (s, e) => await HeartbeatTickAsync();
            _heartbeatTimer.Start();
        }

        private void StopHeartbeat()
        {
            if (_heartbeatTimer != null)
            {
                _heartbeatTimer.Stop();
                _heartbeatTimer.Dispose();
                _heartbeatTimer = null;
            }
        }

        private async Task HeartbeatTickAsync()
        {
            if (_port == null || !_port.IsOpen) return;

            var silentFor = DateTime.UtcNow - _lastStateReceivedUtc;
            if (silentFor > HeartbeatTimeout)
            {
                // The port is open but nothing has come back from the
                // firmware in a while, despite us asking - this is the
                // "connected but unresponsive" case. Surface it instead
                // of leaving the UI looking healthy while nothing works.
                LogReceived?.Invoke(this, $"No response for {silentFor.TotalSeconds:F0}s - device may be unresponsive");
                DeviceUnresponsive?.Invoke(this, EventArgs.Empty);
            }

            try
            {
                await SendCommandAsync("GET");
            }
            catch
            {
                // SendCommandAsync already logs the error; a failed
                // heartbeat write will also just widen "silentFor" above
                // on the next tick if the link is really down.
            }
        }

        public async Task SendCommandAsync(string command)
        {
            if (_port == null || !_port.IsOpen)
            {
                throw new InvalidOperationException("Port is not open");
            }

            try
            {
                await Task.Run(() => _port.WriteLine(command));
                LogReceived?.Invoke(this, $"TX: {command}");
            }
            catch (Exception ex)
            {
                LogReceived?.Invoke(this, $"Send error: {ex.Message}");
                throw;
            }
        }

        // ---- Setting commands (mirror the firmware's SET protocol) ----

        public Task SetFrequencyAsync(double mhz)
        {
            return SendCommandAsync($"SET FREQ {mhz.ToString("F2", CultureInfo.InvariantCulture)}");
        }

        public Task SetPowerAsync(int dbuv)
        {
            return SendCommandAsync($"SET POWER {dbuv}");
        }

        public Task SetAudioLevelAsync(int mv)
        {
            return SendCommandAsync($"SET AUDIOLEVEL {mv}");
        }

        public Task SetPreemphasisAsync(int value)
        {
            return SendCommandAsync($"SET PREEMPHASIS {value}");
        }

        public Task SetStereoAsync(bool stereo)
        {
            return SendCommandAsync($"SET STEREO {(stereo ? 1 : 0)}");
        }

        public Task SetRdsAsync(bool enabled)
        {
            return SendCommandAsync($"SET RDS {(enabled ? 1 : 0)}");
        }

        public Task SetRdsPiAsync(int pi)
        {
            // Firmware accepts decimal or 0xHEX via strtoul(val, NULL, 0)
            return SendCommandAsync($"SET RDSPI 0x{pi:X4}");
        }

        public Task SetRdsStationAsync(string station)
        {
            // Firmware takes the rest of the line verbatim - keep it on one line,
            // no embedded newlines. Station is capped at 8 chars by the firmware.
            var clean = (station ?? "").Replace("\r", "").Replace("\n", "");
            return SendCommandAsync($"SET RDSSTATION {clean}");
        }

        public Task SetRdsTextAsync(string text)
        {
            // Queued/rate-limited on the firmware side (min 3s between sends).
            var clean = (text ?? "").Replace("\r", "").Replace("\n", "");
            return SendCommandAsync($"SET RDSTEXT {clean}");
        }

        public Task SetMuteAsync(bool muted)
        {
            return SendCommandAsync($"SET MUTE {(muted ? 1 : 0)}");
        }

        public Task SetContrastAsync(int value)
        {
            return SendCommandAsync($"SET CONTRAST {value}");
        }

        public Task SaveAsync()
        {
            return SendCommandAsync("SAVE");
        }

        public Task LoadAsync()
        {
            return SendCommandAsync("LOAD");
        }

        public Task RequestStateAsync()
        {
            return SendCommandAsync("GET");
        }

        // Forces a live chip readout (TXDBUV/ANTCAP/NOISE/ASQ/INLEVEL) plus STATE.
        public Task RequestStatusAsync()
        {
            return SendCommandAsync("STATUS");
        }

        private void ReadLoop(CancellationToken ct)
        {
            _lineBuffer.Clear();

            while (!ct.IsCancellationRequested && _port != null && _port.IsOpen)
            {
                try
                {
                    int b = _port.ReadByte();
                    if (b == -1) continue;

                    char c = (char)b;

                    if (c == '\n' || c == '\r')
                    {
                        if (_lineBuffer.Length > 0)
                        {
                            ProcessLine(_lineBuffer.ToString());
                            _lineBuffer.Clear();
                        }
                    }
                    else
                    {
                        _lineBuffer.Append(c);
                    }
                }
                catch (TimeoutException)
                {
                    // Normal - just no data available
                }
                catch (Exception ex)
                {
                    LogReceived?.Invoke(this, $"Read error: {ex.Message}");
                    ConnectionLost?.Invoke(this, EventArgs.Empty);
                    break;
                }
            }
        }

        private void ProcessLine(string line)
        {
            LogReceived?.Invoke(this, $"RX: {line}");

            if (line.StartsWith("STATE "))
            {
                _lastStateReceivedUtc = DateTime.UtcNow;
                StateReceived?.Invoke(this, line);
            }
            else if (line.StartsWith("ERR "))
            {
                ErrorReceived?.Invoke(this, line.Substring(4));
            }
            else if (line.StartsWith("ERR"))
            {
                ErrorReceived?.Invoke(this, line);
            }
            // All other lines are debug/log output - already logged above.
        }

        public void Dispose()
        {
            Disconnect();
        }
    }
}
