using System;
using System.IO;
using System.Net;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Newtonsoft.Json.Linq;

namespace Si4713Controller.Services
{
    public class HttpService : IDisposable
    {
        private readonly HttpListener _listener;
        private CancellationTokenSource _cts;
        private readonly Action<string> _setStation;
        private readonly Action<string> _setRadio;
        public int Port { get; }

        public bool IsRunning => _listener != null && _listener.IsListening;

        public HttpService(int port, Action<string> setStation, Action<string> setRadio, bool listenLocalhostOnly = true)
        {
            Port = port;
            _setStation = setStation ?? throw new ArgumentNullException(nameof(setStation));
            _setRadio = setRadio ?? throw new ArgumentNullException(nameof(setRadio));
            _listener = new HttpListener();
            var prefix = listenLocalhostOnly ? $"http://localhost:{port}/" : $"http://+:{port}/";
            _listener.Prefixes.Add(prefix);
        }

        public void Start()
        {
            if (_listener.IsListening) return;
            _cts = new CancellationTokenSource();
            _listener.Start();
            Task.Run(() => ListenLoopAsync(_cts.Token));
        }

        public void Stop()
        {
            try
            {
                _cts?.Cancel();
                if (_listener.IsListening)
                {
                    _listener.Stop();
                    _listener.Close();
                }
            }
            catch { }
        }

        private async Task ListenLoopAsync(CancellationToken token)
        {
            while (!token.IsCancellationRequested)
            {
                HttpListenerContext ctx;
                try
                {
                    ctx = await _listener.GetContextAsync().ConfigureAwait(false);
                }
                catch (HttpListenerException) { break; }
                catch (ObjectDisposedException) { break; }

                _ = Task.Run(() => HandleContextAsync(ctx));
            }
        }

        private async Task HandleContextAsync(HttpListenerContext ctx)
        {
            var req = ctx.Request;
            var res = ctx.Response;
            string responseText = string.Empty;
            int status = 200;

            try
            {
                var path = req.Url.AbsolutePath.TrimEnd('/').ToLowerInvariant();

                if (req.HttpMethod == "GET")
                {
                    var q = req.QueryString;
                    if (path == "/set")
                    {
                        var station = q["station"];
                        var radio = q["radio"];
                        if (station != null) _setStation?.Invoke(station);
                        if (radio != null) _setRadio?.Invoke(radio);
                        responseText = "OK";
                    }
                    else if (path == "/station")
                    {
                        var station = q["station"];
                        if (string.IsNullOrEmpty(station)) { status = 400; responseText = "Missing station"; }
                        else { _setStation?.Invoke(station); responseText = "OK"; }
                    }
                    else if (path == "/radio")
                    {
                        var radio = q["radio"];
                        if (string.IsNullOrEmpty(radio)) { status = 400; responseText = "Missing radio"; }
                        else { _setRadio?.Invoke(radio); responseText = "OK"; }
                    }
                    else
                    {
                        status = 404; responseText = "Not found";
                    }
                }
                else if (req.HttpMethod == "POST")
                {
                    using (var sr = new StreamReader(req.InputStream, req.ContentEncoding))
                    {
                        var body = await sr.ReadToEndAsync().ConfigureAwait(false);
                        try
                        {
                            var obj = JObject.Parse(body);
                            JToken s;
                            if (obj.TryGetValue("station", StringComparison.OrdinalIgnoreCase, out s) && s.Type == JTokenType.String)
                                _setStation?.Invoke((string)s);
                            JToken r;
                            if (obj.TryGetValue("radio", StringComparison.OrdinalIgnoreCase, out r) && r.Type == JTokenType.String)
                                _setRadio?.Invoke((string)r);
                            responseText = "OK";
                        }
                        catch (Newtonsoft.Json.JsonException)
                        {
                            status = 400; responseText = "Invalid JSON";
                        }
                    }
                }
                else
                {
                    status = 405; responseText = "Method not allowed";
                }
            }
            catch (Exception ex)
            {
                status = 500; responseText = "Server error: " + ex.Message;
            }

            var buffer = Encoding.UTF8.GetBytes(responseText);
            res.StatusCode = status;
            res.ContentType = "text/plain; charset=utf-8";
            res.ContentLength64 = buffer.Length;
            try
            {
                await res.OutputStream.WriteAsync(buffer, 0, buffer.Length).ConfigureAwait(false);
            }
            catch { }
            finally
            {
                res.OutputStream.Close();
            }
        }

        public void Dispose()
        {
            Stop();
            _cts?.Dispose();
        }
    }
}
