using System;
using System.Windows.Threading;
using Si4713Controller.Services;

namespace Si4713Controller.Services
{
    public static class HttpServerController
    {
        private static HttpService _service;

        public static bool IsRunning => _service != null && _service.IsRunning;

        public static int? CurrentPort => _service?.Port;

        public static bool Start(int port, Action<string> setStation, Action<string> setRadio, out Exception error)
        {
            error = null;
            try
            {
                if (_service != null && _service.IsRunning) return true;
                var svc = new HttpService(port, setStation, setRadio, listenLocalhostOnly: true);
                svc.Start();
                // only store if started successfully
                _service = svc;
                return true;
            }
            catch (Exception ex)
            {
                error = ex;
                return false;
            }
        }

        public static void Stop()
        {
            try
            {
                if (_service != null)
                {
                    try { _service.Stop(); } catch { }
                    try { _service.Dispose(); } catch { }
                }
            }
            finally
            {
                _service = null;
            }
        }
    }
}
