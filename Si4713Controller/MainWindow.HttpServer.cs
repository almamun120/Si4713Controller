using System;
using System.Windows;
using System.Windows.Input;
using Si4713Controller.Services;

namespace Si4713Controller
{
    public partial class MainWindow
    {
        private const int DefaultServerPort = 8000;

        // Only digits are allowed in the port field.
        private void TxtServerPort_PreviewTextInput(object sender, TextCompositionEventArgs e)
        {
            foreach (var ch in e.Text)
            {
                if (!char.IsDigit(ch))
                {
                    e.Handled = true;
                    return;
                }
            }
        }

        private void BtnToggleServer_Click(object sender, RoutedEventArgs e)
        {
            if (HttpServerController.IsRunning)
            {
                StopHttpServer();
            }
            else
            {
                StartHttpServer();
            }
        }

        private void StartHttpServer()
        {
            int port = DefaultServerPort;
            var text = txtServerPort?.Text?.Trim();
            if (!string.IsNullOrEmpty(text))
            {
                if (!int.TryParse(text, out port) || port < 1 || port > 65535)
                {
                    MessageBox.Show("Enter a valid port number (1-65535).", "Invalid Port",
                        MessageBoxButton.OK, MessageBoxImage.Warning);
                    return;
                }
            }

            try
            {
                // Rate-limit RDS radio-text sends to about once every 3 seconds,
                // mirroring the firmware's own SET RDSTEXT rate limit.
                TimeSpan rdsRateLimit = TimeSpan.FromSeconds(3);
                DateTime lastRdsSend = DateTime.MinValue;
                object rdsLock = new object();

                Action<string> setStation = station =>
                {
                    try
                    {
                        Dispatcher.BeginInvoke(new Action(() =>
                        {
                            try { if (State != null) State.RdsStation = station ?? string.Empty; } catch { }
                        }));
                    }
                    catch { }
                };

                Action<string> setRadio = radio =>
                {
                    try
                    {
                        bool allowed;
                        lock (rdsLock)
                        {
                            var now = DateTime.UtcNow;
                            allowed = now - lastRdsSend >= rdsRateLimit;
                            if (allowed) lastRdsSend = now;
                        }

                        if (!allowed) return;

                        Dispatcher.BeginInvoke(new Action(() =>
                        {
                            try { SendRdsText(radio ?? string.Empty); } catch { }
                        }));
                    }
                    catch { }
                };

                Exception err;
                bool ok = HttpServerController.Start(port, setStation, setRadio, out err);
                if (ok)
                {
                    BtnToggleServer.Content = "Stop Server";
                    if (txtServerPort != null) txtServerPort.IsEnabled = false;
                    LogMessage($"HTTP server started on port {port}");
                }
                else
                {
                    MessageBox.Show("Failed to start HTTP server:\n" + (err?.ToString() ?? "Unknown error"),
                        "Error", MessageBoxButton.OK, MessageBoxImage.Error);
                }
            }
            catch (Exception ex)
            {
                MessageBox.Show("Failed to start HTTP server:\n" + ex.ToString(), "Error",
                    MessageBoxButton.OK, MessageBoxImage.Error);
            }
        }

        private void StopHttpServer()
        {
            try
            {
                HttpServerController.Stop();
                LogMessage("HTTP server stopped");
            }
            catch (Exception ex)
            {
                MessageBox.Show("Failed to stop HTTP server:\n" + ex.ToString(), "Error",
                    MessageBoxButton.OK, MessageBoxImage.Error);
            }
            finally
            {
                BtnToggleServer.Content = "Start Server";
                if (txtServerPort != null) txtServerPort.IsEnabled = true;
            }
        }

        private void BtnAbout_Click(object sender, RoutedEventArgs e)
        {
            try
            {
                var w = new AboutWindow { Owner = this };
                w.ShowDialog();
            }
            catch { }
        }
    }
}
