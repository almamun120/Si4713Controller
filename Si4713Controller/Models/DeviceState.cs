using System;
using System.ComponentModel;
using System.Runtime.CompilerServices;
using System.Text.RegularExpressions;

namespace Si4713Controller.Models
{
    public class DeviceState : INotifyPropertyChanged
    {
        private double _freq = 89.70;
        private int _power = 115;
        private int _audioLevel = 636;
        private int _preemphasis = 1; // 0=75us(USA) 1=50us(Europe)
        private bool _stereo = true;
        private bool _rdsEnabled = false;
        private int _rdsPi = 0xADAF;
        private string _rdsStation = "MyRadio";
        private string _rdsText = "";
        private bool _muted = false;
        private int _contrast = 40;

        // Live readouts (only refreshed on STATUS mode / explicit request)
        private int _txDbuv = 0;
        private int _antCap = 0;
        private int _noise = 0;
        private int _asq = 0;
        private int _inLevel = 0;

        private bool _connected = false;
        private bool _dirty = false;

        public double Freq
        {
            get => _freq;
            set { _freq = value; OnPropertyChanged(); }
        }

        public int Power
        {
            get => _power;
            set { _power = value; OnPropertyChanged(); }
        }

        public int AudioLevel
        {
            get => _audioLevel;
            set { _audioLevel = value; OnPropertyChanged(); }
        }

        public int Preemphasis
        {
            get => _preemphasis;
            set { _preemphasis = value; OnPropertyChanged(); OnPropertyChanged(nameof(PreemphasisLabel)); }
        }

        public string PreemphasisLabel => Preemphasis == 0 ? "75\u00b5s (USA)" : "50\u00b5s (Europe)";

        public bool Stereo
        {
            get => _stereo;
            set { _stereo = value; OnPropertyChanged(); OnPropertyChanged(nameof(AudioMode)); }
        }

        public string AudioMode => Stereo ? "STEREO" : "MONO";

        public bool RdsEnabled
        {
            get => _rdsEnabled;
            set { _rdsEnabled = value; OnPropertyChanged(); OnPropertyChanged(nameof(RdsModeLabel)); }
        }

        public string RdsModeLabel => RdsEnabled ? "RDS ON" : "RDS OFF";

        public int RdsPi
        {
            get => _rdsPi;
            set { _rdsPi = value; OnPropertyChanged(); OnPropertyChanged(nameof(RdsPiHex)); }
        }

        public string RdsPiHex => "0x" + RdsPi.ToString("X4");

        public string RdsStation
        {
            get => _rdsStation;
            set { _rdsStation = value ?? ""; OnPropertyChanged(); }
        }

        public string RdsText
        {
            get => _rdsText;
            set { _rdsText = value ?? ""; OnPropertyChanged(); }
        }

        public bool Muted
        {
            get => _muted;
            set { _muted = value; OnPropertyChanged(); OnPropertyChanged(nameof(MuteStatus)); }
        }

        public string MuteStatus => Muted ? "MUTED" : "UNMUTED";

        public int Contrast
        {
            get => _contrast;
            set { _contrast = value; OnPropertyChanged(); }
        }

        public int TxDbuv
        {
            get => _txDbuv;
            set { _txDbuv = value; OnPropertyChanged(); }
        }

        public int AntCap
        {
            get => _antCap;
            set { _antCap = value; OnPropertyChanged(); }
        }

        public int Noise
        {
            get => _noise;
            set { _noise = value; OnPropertyChanged(); }
        }

        public int Asq
        {
            get => _asq;
            set { _asq = value; OnPropertyChanged(); }
        }

        public int InLevel
        {
            get => _inLevel;
            set { _inLevel = value; OnPropertyChanged(); }
        }

        public bool Connected
        {
            get => _connected;
            set { _connected = value; OnPropertyChanged(); OnPropertyChanged(nameof(ConnectionStatus)); }
        }

        public string ConnectionStatus => Connected ? "Connected" : "Disconnected";

        public bool Dirty
        {
            get => _dirty;
            set { _dirty = value; OnPropertyChanged(); OnPropertyChanged(nameof(SaveStatus)); }
        }

        public string SaveStatus => Dirty ? "Unsaved Changes" : "Saved";

        public event PropertyChangedEventHandler PropertyChanged;

        protected void OnPropertyChanged([CallerMemberName] string propertyName = null)
        {
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
        }

        // Matches a space that is immediately followed by KEY= (KEY = one or
        // more uppercase letters/digits). This is used instead of a plain
        // space-split because RDSSTATION and RDSTEXT can legitimately contain
        // spaces (the firmware's SET RDSSTATION/RDSTEXT commands take the
        // rest of the line verbatim), which would otherwise break a naive
        // "split on every space" parse of the STATE line.
        private static readonly Regex FieldSplitter = new Regex(@"\s+(?=[A-Z0-9]+=)", RegexOptions.Compiled);

        public void UpdateFromStateLine(string stateLine)
        {
            // Parse: STATE FREQ=99.50 POWER=115 AUDIOLEVEL=636 ... RDSSTATION=My Radio RDSTEXT=Now Playing: Song ... CONN=1 DIRTY=0
            if (string.IsNullOrEmpty(stateLine)) return;

            string body = stateLine;
            if (body.StartsWith("STATE "))
            {
                body = body.Substring(6);
            }

            var parts = FieldSplitter.Split(body);

            foreach (var part in parts)
            {
                int eq = part.IndexOf('=');
                if (eq < 0) continue;

                var key = part.Substring(0, eq);
                var value = part.Substring(eq + 1);

                try
                {
                    switch (key)
                    {
                        case "FREQ":
                            Freq = double.Parse(value, System.Globalization.CultureInfo.InvariantCulture);
                            break;
                        case "POWER":
                            Power = int.Parse(value);
                            break;
                        case "AUDIOLEVEL":
                            AudioLevel = int.Parse(value);
                            break;
                        case "PREEMPHASIS":
                            Preemphasis = int.Parse(value);
                            break;
                        case "STEREO":
                            Stereo = value == "1";
                            break;
                        case "RDS":
                            RdsEnabled = value == "1";
                            break;
                        case "RDSPI":
                            RdsPi = (int)ParseMaybeHex(value);
                            break;
                        case "RDSSTATION":
                            RdsStation = value.TrimEnd();
                            break;
                        case "RDSTEXT":
                            RdsText = value.TrimEnd();
                            break;
                        case "MUTE":
                            Muted = value == "1";
                            break;
                        case "CONTRAST":
                            Contrast = int.Parse(value);
                            break;
                        case "TXDBUV":
                            TxDbuv = int.Parse(value);
                            break;
                        case "ANTCAP":
                            AntCap = int.Parse(value);
                            break;
                        case "NOISE":
                            Noise = int.Parse(value);
                            break;
                        case "ASQ":
                            Asq = int.Parse(value);
                            break;
                        case "INLEVEL":
                            InLevel = int.Parse(value);
                            break;
                        case "CONN":
                            Connected = value == "1";
                            break;
                        case "DIRTY":
                            Dirty = value == "1";
                            break;
                    }
                }
                catch
                {
                    // Ignore parse errors for individual fields
                }
            }
        }

        private static long ParseMaybeHex(string value)
        {
            value = value.Trim();
            if (value.StartsWith("0x", StringComparison.OrdinalIgnoreCase))
            {
                return Convert.ToInt64(value.Substring(2), 16);
            }
            return long.Parse(value);
        }
    }
}
