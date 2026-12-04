// FakeRevitHost: answers MccRvtConverter pipe requests without Revit, for checking the app's client.
//
//   FakeRevitHost.exe [--pipe NAME] [--generic IfcBeam]   (Ctrl+C to stop)
//
// "convert" copies the IFC to the .rvt path and reports counts from the IFC text: IfcColumn ->
// Structural Columns, IfcBeam -> Structural Framing, IfcSlab -> Floors, IfcWall -> Walls,
// IfcGridAxis -> Grids. A class given with --generic is reported as Generic Models instead.
using System;
using System.Collections.Generic;
using System.IO;
using System.Text.RegularExpressions;
using System.Threading;
using Mcc.RvtConverter;

internal static class Program
{
    private static int Main(string[] args)
    {
        string pipe = PipeServer.DefaultPipeName;
        var generic = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        for (int i = 0; i < args.Length; ++i)
        {
            if (args[i] == "--pipe" && i + 1 < args.Length) pipe = args[++i];
            else if (args[i] == "--generic" && i + 1 < args.Length) generic.Add(args[++i]);
            else { Console.Error.WriteLine("usage: FakeRevitHost [--pipe NAME] [--generic IfcClass]"); return 64; }
        }

        var server = new PipeServer(pipe, req => Handle(req, generic), m => Console.Error.WriteLine(m));
        server.Start();
        Console.WriteLine("ready " + pipe);
        var quit = new ManualResetEvent(false);
        Console.CancelKeyPress += (s, e) => { e.Cancel = true; quit.Set(); };
        quit.WaitOne();
        server.Dispose();
        return 0;
    }

    private static Dictionary<string, object> Handle(Dictionary<string, object> req, HashSet<string> generic)
    {
        string op = PipeServer.Str(req, "op");
        if (op == "health")
            return new Dictionary<string, object> { { "ok", true }, { "revit_version", "2023" }, { "addin_version", "fake" }, { "busy", false } };
        if (op != "convert") return PipeServer.Error("unknown op '" + op + "'");
        string ifc = PipeServer.Str(req, "ifc");
        if (string.IsNullOrEmpty(ifc) || !File.Exists(ifc)) return PipeServer.Error("IFC file not found: " + ifc);
        string rvt = PipeServer.Str(req, "rvt") ?? Path.ChangeExtension(ifc, ".rvt");
        string text = File.ReadAllText(ifc);
        File.Copy(ifc, rvt, true);

        var map = new[] { new[] { "IFCCOLUMN", "Structural Columns" }, new[] { "IFCBEAM", "Structural Framing" },
                          new[] { "IFCSLAB", "Floors" }, new[] { "IFCWALL", "Walls" }, new[] { "IFCGRIDAXIS", "Grids" },
                          new[] { "IFCBUILDINGSTOREY", "Levels" } };
        var counts = new Dictionary<string, object> { { "Generic Models", 0 } };
        var listed = new List<object>();
        foreach (var m in map)
        {
            // Entity instances: "#12=IFCBEAM('guid',...". Keys come from the ElementKey property values.
            var hits = Regex.Matches(text, "=" + m[0] + "\\('");
            string cls = "Ifc" + m[0].Substring(3, 1) + m[0].Substring(4).ToLowerInvariant();
            if (m[0] == "IFCGRIDAXIS") cls = "IfcGridAxis";
            if (m[0] == "IFCBUILDINGSTOREY") cls = "IfcBuildingStorey";
            if (generic.Contains(cls))
            {
                counts[m[1]] = 0;
                counts["Generic Models"] = (int)counts["Generic Models"] + hits.Count;
                for (int i = 0; i < hits.Count; ++i)
                    listed.Add(new Dictionary<string, object> { { "revit_id", 1000 + listed.Count }, { "name", cls }, { "ifc_class", cls }, { "element_key", "" }, { "step_id", "" } });
            }
            else counts[m[1]] = hits.Count;
        }
        return new Dictionary<string, object>
        {
            { "ok", true }, { "rvt", Path.GetFullPath(rvt) }, { "ifc", Path.GetFullPath(ifc) }, { "revit_version", "2023" },
            { "template", "fake" }, { "category_table", "" }, { "counts", counts }, { "generic_models", listed }, { "seconds", 0.1 }
        };
    }
}
