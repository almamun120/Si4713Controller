using System;
using System.Reflection;
using System.Windows;
using System.Windows.Controls;

namespace Si4713Controller
{
    public partial class MainWindow
    {
        /// <summary>
        /// Centralized method to update RDS text and trigger device send.
        /// This will update UI-bound State and the txtRdsText TextBox if present,
        /// then attempt to invoke the existing Apply handler (BtnApplyRdsText_Click) if available.
        /// </summary>
        public void SendRdsText(string text)
        {
            // Update UI-bound state on UI thread
            try
            {
                if (Dispatcher != null)
                {
                    Dispatcher.Invoke(() =>
                    {
                        try
                        {
                            if (State != null) State.RdsText = text ?? string.Empty;
                            var tb = this.FindName("txtRdsText") as TextBox;
                            if (tb != null)
                            {
                                tb.Text = text ?? string.Empty;
                            }
                        }
                        catch { }
                    });
                }
            }
            catch { }

            // Try to call existing Apply handler if it exists
            try
            {
                var mi = this.GetType().GetMethod("BtnApplyRdsText_Click", BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.Public);
                if (mi != null)
                {
                    // Attempt to find the Apply button as sender, otherwise pass 'this'
                    object sender = this.FindName("BtnApplyRdsText") ?? this;
                    var args = new RoutedEventArgs();
                    mi.Invoke(this, new object[] { sender, args });
                }
            }
            catch { }
        }
    }
}
