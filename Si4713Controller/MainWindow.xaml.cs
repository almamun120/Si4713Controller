using System;
using System.Globalization;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Shapes;
using System.Windows.Input;
using Si4713Controller.Models;
using Si4713Controller.Services;

namespace Si4713Controller
{
    public partial class MainWindow : Window
    {
        private readonly SerialService _serial;
        public DeviceState State { get; }

        private bool _isUpdatingFromDevice = false;

        public MainWindow()
        {
            // Ensure State is available before InitializeComponent triggers control events
            State = new DeviceState();
            DataContext = this;

            InitializeComponent();
            // HTTP server toggle button + port field are defined directly in XAML.

            this.Loaded += (s, e) =>
            {
                txtFreqDisplay.Text = $"{State.Freq:F2} MHz";
                DrawFreqScale();
            };

            _serial = new SerialService();

            _serial.StateReceived += Serial_StateReceived;
            _serial.ErrorReceived += Serial_ErrorReceived;
            _serial.LogReceived += Serial_LogReceived;
            _serial.ConnectionLost += Serial_ConnectionLost;
            _serial.DeviceUnresponsive += Serial_DeviceUnresponsive;

            PopulateBaudRates();
            RefreshComPorts();
            UpdateConnectionUI();
        }

        // Common baud rates - 9600 matches the firmware's default (Serial.begin(9600)).
        // If you change the firmware's baud rate, just pick the matching value here;
        // no rebuild needed since it's just a dropdown selection.
        private static readonly int[] BaudRateOptions = { 9600, 19200, 38400, 57600, 115200 };

        private void PopulateBaudRates()
        {
            cmbBaudRate.Items.Clear();
            foreach (var rate in BaudRateOptions)
            {
                cmbBaudRate.Items.Add(rate);
            }

            int lastBaud = Si4713Controller.Properties.Settings.Default.LastBaudRate;
            int indexToSelect = Array.IndexOf(BaudRateOptions, lastBaud);
            cmbBaudRate.SelectedIndex = indexToSelect >= 0 ? indexToSelect : 0; // fall back to 9600
        }

        private void CmbBaudRate_SelectionChanged(object sender, SelectionChangedEventArgs e)
        {
            if (cmbBaudRate.SelectedItem is int rate)
            {
                Si4713Controller.Properties.Settings.Default.LastBaudRate = rate;
                Si4713Controller.Properties.Settings.Default.Save();
            }
        }

        private void FreqScale_MouseLeftButtonDown(object sender, MouseButtonEventArgs e)
        {
            try
            {
                var canvas = freqScaleCanvas;
                if (canvas == null || sliderFreq == null) return;

                var p = e.GetPosition(canvas);
                double width = canvas.ActualWidth;
                if (width <= 0) return;

                double ratio = p.X / width;
                ratio = Math.Max(0.0, Math.Min(1.0, ratio));

                double min = sliderFreq.Minimum;
                double max = sliderFreq.Maximum;
                double freq = min + ratio * (max - min);

                freq = Math.Round(freq * 10.0) / 10.0;

                Dispatcher.Invoke(() =>
                {
                    sliderFreq.Value = freq;
                    txtFreqDisplay.Text = $"{freq:F2} MHz";
                });

                if (_serial != null && _serial.IsConnected)
                {
                    ScheduleFreqUpdate();
                }
            }
            catch (Exception ex)
            {
                LogMessage($"Scale click error: {ex.Message}");
            }
        }

        private void RefreshComPorts()
        {
            var ports = _serial.GetAvailablePorts();
            cmbPorts.Items.Clear();

            foreach (var port in ports)
            {
                cmbPorts.Items.Add(port);
            }

            string lastPort = Si4713Controller.Properties.Settings.Default.LastPort;
            int lastPortIndex = -1;
            if (!string.IsNullOrEmpty(lastPort))
            {
                for (int i = 0; i < cmbPorts.Items.Count; i++)
                {
                    if (string.Equals(cmbPorts.Items[i]?.ToString(), lastPort, StringComparison.OrdinalIgnoreCase))
                    {
                        lastPortIndex = i;
                        break;
                    }
                }
            }

            if (lastPortIndex >= 0)
            {
                cmbPorts.SelectedIndex = lastPortIndex;
            }
            else if (cmbPorts.Items.Count > 0)
            {
                cmbPorts.SelectedIndex = 0;
            }

            LogMessage($"Found {ports.Length} COM port(s)");
        }

        private async void BtnConnect_Click(object sender, RoutedEventArgs e)
        {
            if (_serial.IsConnected)
            {
                _serial.Disconnect();
                UpdateConnectionUI();
                LogMessage("Disconnected");
            }
            else
            {
                if (cmbPorts.SelectedItem == null)
                {
                    MessageBox.Show("Please select a COM port", "Connection Error",
                        MessageBoxButton.OK, MessageBoxImage.Warning);
                    return;
                }

                var portName = cmbPorts.SelectedItem.ToString();
                int baudRate = (cmbBaudRate.SelectedItem is int b) ? b : 9600;
                LogMessage($"Connecting to {portName} at {baudRate} baud...");

                bool success = await _serial.ConnectAsync(portName, baudRate);

                if (success)
                {
                    UpdateConnectionUI();
                    LogMessage($"Connected to {portName}");
                    txtStatus.Text = $"Connected to {portName}";

                    // Remember this port/baud combo as the default for next time.
                    Si4713Controller.Properties.Settings.Default.LastPort = portName;
                    Si4713Controller.Properties.Settings.Default.LastBaudRate = baudRate;
                    Si4713Controller.Properties.Settings.Default.Save();
                }
                else
                {
                    MessageBox.Show($"Failed to connect to {portName}", "Connection Error",
                        MessageBoxButton.OK, MessageBoxImage.Error);
                }
            }
        }

        private void BtnRefresh_Click(object sender, RoutedEventArgs e)
        {
            RefreshComPorts();
        }

        private void UpdateConnectionUI()
        {
            bool connected = _serial.IsConnected;
            btnConnect.Content = connected ? "Disconnect" : "Connect";
            cmbPorts.IsEnabled = !connected;
            cmbBaudRate.IsEnabled = !connected;

            sliderFreq.IsEnabled = connected;
            sliderPower.IsEnabled = connected;
            sliderAudioLevel.IsEnabled = connected;
            sliderContrast.IsEnabled = connected;
            btnPreemphasis.IsEnabled = connected;
            btnStereo.IsEnabled = connected;
            btnMute.IsEnabled = connected;
            btnRds.IsEnabled = connected;
            btnSave.IsEnabled = connected;
            btnLoad.IsEnabled = connected;
            btnRefreshStatus.IsEnabled = connected;
        }

        private void Serial_StateReceived(object sender, string stateLine)
        {
            Dispatcher.Invoke(() =>
            {
                if (_unresponsiveWarningShown)
                {
                    _unresponsiveWarningShown = false;
                    txtStatus.Text = "Device responding again";
                    LogMessage("Device is responding again");
                }

                _isUpdatingFromDevice = true;
                State.UpdateFromStateLine(stateLine);

                try
                {
                    sliderFreq.Value = State.Freq;
                    txtFreqDisplay.Text = $"{State.Freq:F2} MHz";
                }
                catch { }

                _isUpdatingFromDevice = false;
            });
        }

        private void Serial_ErrorReceived(object sender, string error)
        {
            Dispatcher.Invoke(() =>
            {
                LogMessage($"ERROR: {error}");
                MessageBox.Show(error, "Device Error", MessageBoxButton.OK, MessageBoxImage.Warning);
            });
        }

        private void Serial_LogReceived(object sender, string log)
        {
            Dispatcher.Invoke(() => LogMessage(log));
        }

        private void Serial_ConnectionLost(object sender, EventArgs e)
        {
            Dispatcher.Invoke(() =>
            {
                UpdateConnectionUI();
                LogMessage("Connection lost!");
                MessageBox.Show("Connection to device lost", "Connection Error",
                    MessageBoxButton.OK, MessageBoxImage.Error);
            });
        }

        private bool _unresponsiveWarningShown = false;

        // The port is still open, but the firmware hasn't answered a GET
        // in a while - most often either (a) it's mid-reboot from its own
        // watchdog auto-recovery (wait ~20-30s, it should come back on its
        // own and this warning will clear on the next STATE line), or
        // (b) it's genuinely stuck and needs a manual reset/reconnect.
        // Only shown once per stall so it doesn't nag every heartbeat tick.
        private void Serial_DeviceUnresponsive(object sender, EventArgs e)
        {
            Dispatcher.Invoke(() =>
            {
                if (_unresponsiveWarningShown) return;
                _unresponsiveWarningShown = true;

                txtStatus.Text = "Device not responding...";
                LogMessage("WARNING: Device connected but not responding to commands");
            });
        }

        private void LogMessage(string message)
        {
            var timestamp = DateTime.Now.ToString("HH:mm:ss.fff");
            txtLog.AppendText($"[{timestamp}] {message}\n");
            txtLog.ScrollToEnd();
        }

        private void BtnClearLog_Click(object sender, RoutedEventArgs e)
        {
            txtLog.Clear();
        }

        // ==========================================================
        // Frequency
        // ==========================================================
        private void SliderFreq_ValueChanged(object sender, RoutedPropertyChangedEventArgs<double> e)
        {
            txtFreqDisplay.Text = $"{sliderFreq.Value:F2} MHz";

            if (_isUpdatingFromDevice || _serial == null || !_serial.IsConnected) return;

            ScheduleFreqUpdate();
        }

        private void SliderFreq_SizeChanged(object sender, SizeChangedEventArgs e)
        {
            DrawFreqScale();
        }

        private void DrawFreqScale()
        {
            try
            {
                var canvas = freqScaleCanvas;
                if (canvas == null || sliderFreq == null) return;

                canvas.Children.Clear();

                double min = sliderFreq.Minimum;
                double max = sliderFreq.Maximum;
                double width = canvas.ActualWidth;
                double height = canvas.ActualHeight;
                if (width <= 0 || height <= 0) return;

                double majorStep = 1.0;
                double minorStep = 0.2;

                double majorTickLen = height * 0.6;
                double minorTickLen = height * 0.35;
                double labelTop = majorTickLen + 2;
                double fontSize = Math.Max(10, height * 0.35);

                for (double v = min; v <= max + 1e-6; v += minorStep)
                {
                    double ratio = (v - min) / (max - min);
                    double x = ratio * width;

                    bool isMajor = Math.Abs(v - Math.Round(v)) < 1e-6;

                    var line = new Line
                    {
                        X1 = x,
                        X2 = x,
                        Y1 = 0,
                        Y2 = isMajor ? majorTickLen : minorTickLen,
                        Stroke = Brushes.Gray,
                        StrokeThickness = isMajor ? 1.4 : 0.9
                    };

                    canvas.Children.Add(line);

                    if (isMajor)
                    {
                        var lbl = new TextBlock
                        {
                            Text = $"{v:0}",
                            Foreground = Brushes.LightGray,
                            FontSize = fontSize
                        };
                        Canvas.SetLeft(lbl, Math.Max(0, x - 10));
                        Canvas.SetTop(lbl, labelTop);
                        canvas.Children.Add(lbl);
                    }
                }
            }
            catch
            {
                // ignore drawing errors
            }
        }

        // Debounce timers - one per rapidly-adjustable slider, mirroring the
        // pattern used for frequency: coalesce fast slider drags into a single
        // serial command instead of flooding the link.
        private System.Timers.Timer _freqDebounceTimer;
        private double _pendingFreq;
        private readonly object _freqLock = new object();

        private System.Timers.Timer _powerDebounceTimer;
        private int _pendingPower;
        private readonly object _powerLock = new object();

        private System.Timers.Timer _audioLevelDebounceTimer;
        private int _pendingAudioLevel;
        private readonly object _audioLevelLock = new object();

        private System.Timers.Timer _contrastDebounceTimer;
        private int _pendingContrast;
        private readonly object _contrastLock = new object();

        private void ScheduleFreqUpdate()
        {
            lock (_freqLock)
            {
                _pendingFreq = sliderFreq.Value;

                if (_freqDebounceTimer == null)
                {
                    _freqDebounceTimer = new System.Timers.Timer(200) { AutoReset = false };
                    _freqDebounceTimer.Elapsed += async (s, e) => await SendPendingFrequencyAsync();
                }

                _freqDebounceTimer.Stop();
                _freqDebounceTimer.Start();
            }
        }

        private async System.Threading.Tasks.Task SendPendingFrequencyAsync()
        {
            double freq;
            lock (_freqLock) { freq = _pendingFreq; }

            Dispatcher.Invoke(() => sliderFreq.IsEnabled = false);
            try
            {
                if (_serial != null && _serial.IsConnected)
                {
                    await _serial.SetFrequencyAsync(freq);
                }
            }
            catch (Exception ex)
            {
                LogMessage($"Error setting frequency: {ex.Message}");
            }
            finally
            {
                Dispatcher.Invoke(() => sliderFreq.IsEnabled = true);
            }
        }

        private async void BtnFreqFineUp_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            await _serial.SetFrequencyAsync(State.Freq + 0.1);
        }

        private async void BtnFreqFineDown_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            await _serial.SetFrequencyAsync(State.Freq - 0.1);
        }

        private async void BtnFreqCoarseUp_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            await _serial.SetFrequencyAsync(State.Freq + 1.0);
        }

        private async void BtnFreqCoarseDown_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            await _serial.SetFrequencyAsync(State.Freq - 1.0);
        }

        // ==========================================================
        // TX Power
        // ==========================================================
        private void SliderPower_ValueChanged(object sender, RoutedPropertyChangedEventArgs<double> e)
        {
            if (sender is Slider s)
            {
                State.Power = Math.Min(120, Math.Max(88, (int)Math.Round(s.Value)));
            }

            if (_isUpdatingFromDevice || _serial == null || !_serial.IsConnected) return;
            SchedulePowerUpdate();
        }

        private async void BtnPowerUp_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            int v = Math.Min(120, State.Power + 1);
            State.Power = v;
            await _serial.SetPowerAsync(v);
        }

        private async void BtnPowerDown_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            int v = Math.Max(88, State.Power - 1);
            State.Power = v;
            await _serial.SetPowerAsync(v);
        }

        private void SchedulePowerUpdate()
        {
            lock (_powerLock)
            {
                _pendingPower = (int)Math.Round(sliderPower.Value);

                if (_powerDebounceTimer == null)
                {
                    _powerDebounceTimer = new System.Timers.Timer(200) { AutoReset = false };
                    _powerDebounceTimer.Elapsed += async (s, e) => await SendPendingPowerAsync();
                }

                _powerDebounceTimer.Stop();
                _powerDebounceTimer.Start();
            }
        }

        private async System.Threading.Tasks.Task SendPendingPowerAsync()
        {
            int val;
            lock (_powerLock) { val = _pendingPower; }

            try
            {
                if (_serial != null && _serial.IsConnected)
                {
                    await _serial.SetPowerAsync(val);
                }
            }
            catch (Exception ex)
            {
                LogMessage($"Error setting power: {ex.Message}");
            }
        }

        // ==========================================================
        // Audio Line Level
        // ==========================================================
        private void SliderAudioLevel_ValueChanged(object sender, RoutedPropertyChangedEventArgs<double> e)
        {
            if (sender is Slider s)
            {
                State.AudioLevel = Math.Min(1023, Math.Max(0, (int)Math.Round(s.Value)));
            }

            if (_isUpdatingFromDevice || _serial == null || !_serial.IsConnected) return;
            ScheduleAudioLevelUpdate();
        }

        private async void BtnAudioLevelUp_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            int v = Math.Min(1023, State.AudioLevel + 20);
            State.AudioLevel = v;
            await _serial.SetAudioLevelAsync(v);
        }

        private async void BtnAudioLevelDown_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            int v = Math.Max(0, State.AudioLevel - 20);
            State.AudioLevel = v;
            await _serial.SetAudioLevelAsync(v);
        }

        private void ScheduleAudioLevelUpdate()
        {
            lock (_audioLevelLock)
            {
                _pendingAudioLevel = (int)Math.Round(sliderAudioLevel.Value);

                if (_audioLevelDebounceTimer == null)
                {
                    _audioLevelDebounceTimer = new System.Timers.Timer(200) { AutoReset = false };
                    _audioLevelDebounceTimer.Elapsed += async (s, e) => await SendPendingAudioLevelAsync();
                }

                _audioLevelDebounceTimer.Stop();
                _audioLevelDebounceTimer.Start();
            }
        }

        private async System.Threading.Tasks.Task SendPendingAudioLevelAsync()
        {
            int val;
            lock (_audioLevelLock) { val = _pendingAudioLevel; }

            try
            {
                if (_serial != null && _serial.IsConnected)
                {
                    await _serial.SetAudioLevelAsync(val);
                }
            }
            catch (Exception ex)
            {
                LogMessage($"Error setting audio level: {ex.Message}");
            }
        }

        // ==========================================================
        // Contrast
        // ==========================================================
        private void SliderContrast_ValueChanged(object sender, RoutedPropertyChangedEventArgs<double> e)
        {
            if (sender is Slider s)
            {
                State.Contrast = Math.Min(255, Math.Max(0, (int)Math.Round(s.Value)));
            }

            if (_isUpdatingFromDevice || _serial == null || !_serial.IsConnected) return;
            ScheduleContrastUpdate();
        }

        private async void BtnContrastUp_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            int v = Math.Min(255, State.Contrast + 1);
            State.Contrast = v;
            await _serial.SetContrastAsync(v);
        }

        private async void BtnContrastDown_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            int v = Math.Max(0, State.Contrast - 1);
            State.Contrast = v;
            await _serial.SetContrastAsync(v);
        }

        private void ScheduleContrastUpdate()
        {
            lock (_contrastLock)
            {
                _pendingContrast = (int)Math.Round(sliderContrast.Value);

                if (_contrastDebounceTimer == null)
                {
                    _contrastDebounceTimer = new System.Timers.Timer(200) { AutoReset = false };
                    _contrastDebounceTimer.Elapsed += async (s, e) => await SendPendingContrastAsync();
                }

                _contrastDebounceTimer.Stop();
                _contrastDebounceTimer.Start();
            }
        }

        private async System.Threading.Tasks.Task SendPendingContrastAsync()
        {
            int val;
            lock (_contrastLock) { val = _pendingContrast; }

            try
            {
                if (_serial != null && _serial.IsConnected)
                {
                    await _serial.SetContrastAsync(val);
                }
            }
            catch (Exception ex)
            {
                LogMessage($"Error setting contrast: {ex.Message}");
            }
        }

        // ==========================================================
        // Toggles: Preemphasis, Stereo, Mute, RDS enable
        // ==========================================================
        private async void BtnPreemphasis_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            int next = State.Preemphasis == 0 ? 1 : 0;
            await _serial.SetPreemphasisAsync(next);
        }

        private async void BtnStereo_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            await _serial.SetStereoAsync(!State.Stereo);
        }

        private async void BtnMute_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            await _serial.SetMuteAsync(!State.Muted);
        }

        private async void BtnRds_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            await _serial.SetRdsAsync(!State.RdsEnabled);
        }

        // ==========================================================
        // RDS PI / Station / Text
        // ==========================================================
        private async void BtnApplyRdsPi_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;

            var text = txtRdsPi.Text?.Trim() ?? "";
            int pi;
            try
            {
                if (text.StartsWith("0x", StringComparison.OrdinalIgnoreCase))
                {
                    pi = Convert.ToInt32(text.Substring(2), 16);
                }
                else
                {
                    pi = int.Parse(text, NumberStyles.Integer, CultureInfo.InvariantCulture);
                }
            }
            catch
            {
                MessageBox.Show("Enter the PI as hex (e.g. 0xADAF) or decimal.", "Invalid PI",
                    MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }

            await _serial.SetRdsPiAsync(pi);
        }

        private async void BtnApplyRdsStation_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            await _serial.SetRdsStationAsync(txtRdsStation.Text);
        }

        private async void BtnApplyRdsText_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            await _serial.SetRdsTextAsync(txtRdsText.Text);
        }

        // ==========================================================
        // Live status readout
        // ==========================================================
        private async void BtnRefreshStatus_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;
            await _serial.RequestStatusAsync();
        }

        // ==========================================================
        // EEPROM
        // ==========================================================
        private async void BtnSave_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;

            var result = MessageBox.Show("Save current settings to EEPROM?", "Confirm Save",
                MessageBoxButton.YesNo, MessageBoxImage.Question);

            if (result == MessageBoxResult.Yes)
            {
                await _serial.SaveAsync();
                txtStatus.Text = "Settings saved to EEPROM";
            }
        }

        private async void BtnLoad_Click(object sender, RoutedEventArgs e)
        {
            if (!_serial.IsConnected) return;

            var result = MessageBox.Show("Load settings from EEPROM? Current unsaved changes will be lost.",
                "Confirm Load", MessageBoxButton.YesNo, MessageBoxImage.Question);

            if (result == MessageBoxResult.Yes)
            {
                await _serial.LoadAsync();
                txtStatus.Text = "Settings loaded from EEPROM";
            }
        }

        protected override void OnClosed(EventArgs e)
        {
            if (_serial != null)
            {
                _serial.Dispose();
            }
            base.OnClosed(e);
        }
    }
}
