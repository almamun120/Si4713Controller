using System;
using System.Globalization;
using System.Text.RegularExpressions;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;

namespace Si4713Controller
{
    /// <summary>
    /// Lets the user double-click the big blue frequency readout and type a
    /// frequency directly (digits 0-9 and '.' only).
    ///   Enter      -> apply the typed frequency
    ///   Escape     -> cancel and revert
    ///   Backspace  -> handled natively by the TextBox
    ///   + / -      -> nudge by 0.1 MHz while editing (sent immediately)
    ///   * / /      -> nudge by 1.0 MHz while editing (sent immediately)
    /// If the typed value isn't a valid frequency (unparsable, or outside
    /// 76.0-108.0) when Enter is pressed, nothing happens - no warning, no
    /// partial update. The display just reverts to the last known value.
    /// </summary>
    public partial class MainWindow
    {
        private const double FreqMin = 76.0;
        private const double FreqMax = 108.0;

        // Only digits with at most a single decimal point (e.g. "99", "99.", "99.5").
        private static readonly Regex FreqInputRegex = new Regex(@"^[0-9]*\.?[0-9]*$", RegexOptions.Compiled);

        // The TextBlock's hit-test area is only its rendered glyph box, which
        // makes double-clicks easy to miss with a bubbling MouseLeftButtonDown
        // handler. Using PreviewMouseLeftButtonDown (tunneling) on both the
        // surrounding Border (full rectangle, transparent background) and the
        // TextBlock itself catches a double-click anywhere in that area.
        private void FreqDisplayContainer_PreviewMouseLeftButtonDown(object sender, MouseButtonEventArgs e)
        {
            if (e.ClickCount < 2) return; // require a double-click
            e.Handled = true;
            // Edit mode can be entered even when not connected; the value is
            // only sent to the device once a connection is present.
            EnterFreqEditMode();
        }

        private void TxtFreqDisplay_PreviewMouseLeftButtonDown(object sender, MouseButtonEventArgs e)
        {
            // Forward clicks that land directly on the TextBlock to the same logic.
            FreqDisplayContainer_PreviewMouseLeftButtonDown(sender, e);
        }

        private void EnterFreqEditMode()
        {
            txtFreqEdit.Text = State.Freq.ToString("F1", CultureInfo.InvariantCulture);
            txtFreqDisplay.Visibility = Visibility.Collapsed;
            txtFreqEdit.Visibility = Visibility.Visible;
            txtFreqEdit.Focus();
            txtFreqEdit.SelectAll();
        }

        private void ExitFreqEditMode()
        {
            txtFreqEdit.Visibility = Visibility.Collapsed;
            txtFreqDisplay.Visibility = Visibility.Visible;
        }

        private void TxtFreqEdit_PreviewTextInput(object sender, TextCompositionEventArgs e)
        {
            var proposed = PredictText(txtFreqEdit, e.Text);
            e.Handled = !FreqInputRegex.IsMatch(proposed);
        }

        private void TxtFreqEdit_Pasting(object sender, DataObjectPastingEventArgs e)
        {
            if (e.DataObject.GetDataPresent(DataFormats.Text))
            {
                var text = (string)e.DataObject.GetData(DataFormats.Text);
                var proposed = PredictText(txtFreqEdit, text);
                if (!FreqInputRegex.IsMatch(proposed))
                {
                    e.CancelCommand();
                }
            }
            else
            {
                e.CancelCommand();
            }
        }

        private static string PredictText(TextBox box, string input)
        {
            var text = box.Text ?? string.Empty;
            int start = box.SelectionStart;
            int len = box.SelectionLength;
            if (start < 0) start = 0;
            if (start > text.Length) start = text.Length;
            if (start + len > text.Length) len = text.Length - start;
            return text.Remove(start, len).Insert(start, input ?? string.Empty);
        }

        private async void TxtFreqEdit_PreviewKeyDown(object sender, KeyEventArgs e)
        {
            switch (e.Key)
            {
                case Key.Enter:
                    e.Handled = true;
                    await CommitFreqEditAsync();
                    break;
                case Key.Escape:
                    e.Handled = true;
                    ExitFreqEditMode();
                    break;
                case Key.Add:
                case Key.OemPlus:
                    e.Handled = true;
                    await NudgeFreqAsync(0.1);
                    break;
                case Key.Subtract:
                case Key.OemMinus:
                    e.Handled = true;
                    await NudgeFreqAsync(-0.1);
                    break;
                case Key.Multiply:
                    e.Handled = true;
                    await NudgeFreqAsync(1.0);
                    break;
                case Key.Divide:
                    e.Handled = true;
                    await NudgeFreqAsync(-1.0);
                    break;
                // Backspace, digits and '.' are all handled natively by the TextBox.
            }
        }

        private async System.Threading.Tasks.Task NudgeFreqAsync(double delta)
        {
            double current;
            if (!double.TryParse(txtFreqEdit.Text, NumberStyles.Float, CultureInfo.InvariantCulture, out current))
            {
                current = State.Freq;
            }

            double next = Math.Round(current + delta, 1, MidpointRounding.AwayFromZero);
            next = Math.Min(FreqMax, Math.Max(FreqMin, next));

            txtFreqEdit.Text = next.ToString("F1", CultureInfo.InvariantCulture);
            txtFreqEdit.CaretIndex = txtFreqEdit.Text.Length;

            if (_serial != null && _serial.IsConnected)
            {
                try
                {
                    await _serial.SetFrequencyAsync(next);
                }
                catch (Exception ex)
                {
                    LogMessage($"Error setting frequency: {ex.Message}");
                }
            }
        }

        private async System.Threading.Tasks.Task CommitFreqEditAsync()
        {
            double value;
            bool valid = double.TryParse(txtFreqEdit.Text, NumberStyles.Float, CultureInfo.InvariantCulture, out value)
                         && value >= FreqMin && value <= FreqMax;

            if (!valid)
            {
                // Invalid frequency: do nothing except close the editor -
                // the previous value stays in place. No warning shown.
                ExitFreqEditMode();
                return;
            }

            value = Math.Round(value, 1, MidpointRounding.AwayFromZero);
            ExitFreqEditMode();

            if (_serial != null && _serial.IsConnected)
            {
                try
                {
                    await _serial.SetFrequencyAsync(value);
                }
                catch (Exception ex)
                {
                    LogMessage($"Error setting frequency: {ex.Message}");
                }
            }
            else
            {
                txtFreqDisplay.Text = $"{value:F2} MHz";
            }
        }

        private async void TxtFreqEdit_LostFocus(object sender, RoutedEventArgs e)
        {
            if (txtFreqEdit.Visibility == Visibility.Visible)
            {
                await CommitFreqEditAsync();
            }
        }
    }
}
