// Named-pipe request server used by the Revit add-in. It has no Revit dependency, so the
// FakeRevitHost console app (addin/FakeRevitHost) runs the same code for tests.
//
// Protocol: one JSON object per line in, one JSON object per line out, any number of requests per
// connection. Only the current Windows user may connect, and never over the network.
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Pipes;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

namespace Mcc.RvtConverter
{
    public sealed class PipeServer : IDisposable
    {
        public const string DefaultPipeName = "mcc-rvt-converter";

        private readonly string _name;
        private readonly Func<Dictionary<string, object>, Dictionary<string, object>> _handler;
        private readonly Action<string> _log;
        private readonly ManualResetEvent _stop = new ManualResetEvent(false);
        private Thread _thread;

        public PipeServer(string name, Func<Dictionary<string, object>, Dictionary<string, object>> handler, Action<string> log)
        {
            _name = name;
            _handler = handler;
            _log = log ?? (_ => { });
        }

        public static JavaScriptSerializer Json()
        {
            return new JavaScriptSerializer { MaxJsonLength = int.MaxValue, RecursionLimit = 64 };
        }

        // Creates the pipe once on the calling thread so that a second Revit with this add-in fails loudly
        // (only one instance of the pipe may exist), then serves it on a background thread.
        public void Start()
        {
            NamedPipeServerStream first = Create();
            _thread = new Thread(() => Loop(first)) { IsBackground = true, Name = "MccRvtConverter pipe" };
            _thread.Start();
        }

        public void Dispose()
        {
            _stop.Set();
            if (_thread != null && !_thread.Join(2000)) _log("pipe thread did not stop in time");
        }

        private NamedPipeServerStream Create()
        {
            var security = new PipeSecurity();
            SecurityIdentifier user = WindowsIdentity.GetCurrent().User;
            security.AddAccessRule(new PipeAccessRule(user, PipeAccessRights.ReadWrite | PipeAccessRights.CreateNewInstance, AccessControlType.Allow));
            security.AddAccessRule(new PipeAccessRule(new SecurityIdentifier(WellKnownSidType.NetworkSid, null), PipeAccessRights.FullControl, AccessControlType.Deny));
            return new NamedPipeServerStream(_name, PipeDirection.InOut, 1, PipeTransmissionMode.Byte,
                                             PipeOptions.Asynchronous, 64 * 1024, 64 * 1024, security);
        }

        private void Loop(NamedPipeServerStream pipe)
        {
            while (!_stop.WaitOne(0))
            {
                try
                {
                    if (pipe == null) pipe = Create();
                    IAsyncResult ar = pipe.BeginWaitForConnection(null, null);
                    if (WaitHandle.WaitAny(new[] { ar.AsyncWaitHandle, _stop }) == 1) break;
                    pipe.EndWaitForConnection(ar);
                    Serve(pipe);
                }
                catch (Exception ex)
                {
                    _log("pipe error: " + ex.Message);
                    Thread.Sleep(200);
                }
                finally
                {
                    if (pipe != null)
                    {
                        try { if (pipe.IsConnected) pipe.Disconnect(); } catch (IOException) { }
                        pipe.Dispose();
                        pipe = null;
                    }
                }
            }
            if (pipe != null) pipe.Dispose();
        }

        private void Serve(NamedPipeServerStream pipe)
        {
            var utf8 = new UTF8Encoding(false);
            var reader = new StreamReader(pipe, utf8, false, 4096, true);
            var writer = new StreamWriter(pipe, utf8, 4096, true) { NewLine = "\n", AutoFlush = true };
            JavaScriptSerializer json = Json();
            string line;
            while (!_stop.WaitOne(0) && (line = reader.ReadLine()) != null)
            {
                if (line.Trim().Length == 0) continue;
                Dictionary<string, object> reply;
                try
                {
                    var request = json.DeserializeObject(line) as Dictionary<string, object>;
                    if (request == null) throw new ArgumentException("request must be a JSON object");
                    reply = _handler(request);
                }
                catch (Exception ex)
                {
                    reply = Error(ex.Message);
                }
                writer.WriteLine(json.Serialize(reply));
            }
        }

        public static Dictionary<string, object> Error(string message)
        {
            return new Dictionary<string, object> { { "ok", false }, { "error", message } };
        }

        public static string Str(Dictionary<string, object> d, string key)
        {
            object v;
            return d.TryGetValue(key, out v) && v != null ? Convert.ToString(v) : null;
        }
    }
}
