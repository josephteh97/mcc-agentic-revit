// Revit 2023 external application: serves conversion requests from MCC BIM Studio.
//
// The pipe is read on a background thread, but the Revit API may only be used on Revit's main thread,
// so each request is queued and run by an ExternalEvent; the pipe thread waits for its result.
using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using Autodesk.Revit.UI;

namespace Mcc.RvtConverter
{
    public sealed class App : IExternalApplication
    {
        private PipeServer _server;
        private ExternalEvent _event;
        private RequestHandler _handler;
        private string _revitVersion = "";
        private static readonly string LogPath = Path.Combine(Path.GetTempPath(), "MccRvtConverter.log");

        public Result OnStartup(UIControlledApplication app)
        {
            try
            {
                _revitVersion = app.ControlledApplication.VersionNumber;
                _handler = new RequestHandler(Log);
                _event = ExternalEvent.Create(_handler);
                _server = new PipeServer(PipeServer.DefaultPipeName, Handle, Log);
                _server.Start();
                Log("listening on \\\\.\\pipe\\" + PipeServer.DefaultPipeName + " (Revit " + _revitVersion + ")");
                return Result.Succeeded;
            }
            catch (Exception ex)
            {
                // Most likely another Revit already serves the pipe. Revit keeps running without the converter.
                Log("not started: " + ex.Message);
                return Result.Failed;
            }
        }

        public Result OnShutdown(UIControlledApplication app)
        {
            if (_server != null) _server.Dispose();
            if (_event != null) _event.Dispose();
            return Result.Succeeded;
        }

        // Runs on the pipe thread.
        private Dictionary<string, object> Handle(Dictionary<string, object> request)
        {
            string op = PipeServer.Str(request, "op");
            if (op == "health")
            {
                return new Dictionary<string, object>
                {
                    { "ok", true }, { "revit_version", _revitVersion },
                    { "addin_version", typeof(App).Assembly.GetName().Version.ToString() },
                    { "pid", System.Diagnostics.Process.GetCurrentProcess().Id }, { "busy", _handler.Busy }
                };
            }
            if (op != "convert") return PipeServer.Error("unknown op '" + op + "' (expected health or convert)");

            string ifc = PipeServer.Str(request, "ifc");
            if (string.IsNullOrEmpty(ifc) || !File.Exists(ifc)) return PipeServer.Error("IFC file not found: " + ifc);
            string rvt = PipeServer.Str(request, "rvt");
            if (string.IsNullOrEmpty(rvt)) rvt = Path.ChangeExtension(ifc, ".rvt");
            int timeout = 1800;
            string t = PipeServer.Str(request, "timeout_s");
            if (t != null) int.TryParse(t, out timeout);

            var job = new ConversionJob { Ifc = Path.GetFullPath(ifc), Rvt = Path.GetFullPath(rvt) };
            _handler.Enqueue(job);
            ExternalEventRequest raised = _event.Raise();
            if (raised == ExternalEventRequest.Denied || raised == ExternalEventRequest.TimedOut)
                return PipeServer.Error("Revit refused the request (" + raised + "); close any open dialog in Revit and retry");
            if (!job.Done.Wait(TimeSpan.FromSeconds(Math.Max(10, timeout))))
                return PipeServer.Error("Revit did not finish within " + timeout + " s; it may be busy or showing a dialog");
            return job.Result;
        }

        internal static void Log(string message)
        {
            try { File.AppendAllText(LogPath, DateTime.Now.ToString("s") + " " + message + Environment.NewLine); }
            catch (IOException) { }
        }
    }

    internal sealed class ConversionJob
    {
        public string Ifc, Rvt;
        public Dictionary<string, object> Result;
        public readonly ManualResetEventSlim Done = new ManualResetEventSlim(false);
    }

    internal sealed class RequestHandler : IExternalEventHandler
    {
        private readonly ConcurrentQueue<ConversionJob> _queue = new ConcurrentQueue<ConversionJob>();
        private readonly Action<string> _log;
        private volatile bool _busy;

        public RequestHandler(Action<string> log) { _log = log; }
        public bool Busy { get { return _busy || !_queue.IsEmpty; } }
        public void Enqueue(ConversionJob job) { _queue.Enqueue(job); }
        public string GetName() { return "MCC IFC to RVT conversion"; }

        // Runs on Revit's main thread.
        public void Execute(UIApplication uiapp)
        {
            ConversionJob job;
            while (_queue.TryDequeue(out job))
            {
                _busy = true;
                try
                {
                    _log("convert " + job.Ifc + " -> " + job.Rvt);
                    job.Result = Converter.Convert(uiapp.Application, job.Ifc, job.Rvt);
                }
                catch (Exception ex)
                {
                    _log("convert failed: " + ex);
                    job.Result = PipeServer.Error("conversion failed: " + ex.Message);
                }
                finally
                {
                    _busy = false;
                    job.Done.Set();
                }
            }
        }
    }
}
