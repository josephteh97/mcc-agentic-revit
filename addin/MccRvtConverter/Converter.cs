// Opens an IFC file in Revit, saves it as .rvt and reports what landed in which Revit category.
// Must run on Revit's main thread (called from the ExternalEvent handler).
using System;
using System.Collections.Generic;
using System.IO;
using Autodesk.Revit.ApplicationServices;
using Autodesk.Revit.DB;
using Autodesk.Revit.DB.IFC;

namespace Mcc.RvtConverter
{
    internal static class Converter
    {
        private static readonly KeyValuePair<string, BuiltInCategory>[] Categories =
        {
            new KeyValuePair<string, BuiltInCategory>("Structural Columns", BuiltInCategory.OST_StructuralColumns),
            new KeyValuePair<string, BuiltInCategory>("Structural Framing", BuiltInCategory.OST_StructuralFraming),
            new KeyValuePair<string, BuiltInCategory>("Floors", BuiltInCategory.OST_Floors),
            new KeyValuePair<string, BuiltInCategory>("Walls", BuiltInCategory.OST_Walls),
            new KeyValuePair<string, BuiltInCategory>("Grids", BuiltInCategory.OST_Grids),
            new KeyValuePair<string, BuiltInCategory>("Levels", BuiltInCategory.OST_Levels),
            new KeyValuePair<string, BuiltInCategory>("Generic Models", BuiltInCategory.OST_GenericModel),
        };

        private const int MaxListed = 200;

        public static Dictionary<string, object> Convert(Application app, string ifc, string rvt)
        {
            if (!string.Equals(Path.GetExtension(rvt), ".rvt", StringComparison.OrdinalIgnoreCase))
                return PipeServer.Error("output must be a .rvt file: " + rvt);
            Directory.CreateDirectory(Path.GetDirectoryName(rvt));

            // Same options as Revit's own File > Open > IFC (journal: Intent 0 = Parametric, AutoJoin, Correct Off Axis).
            // Reference intent goes through "Open IFC Reference File", which crashed in plan-topology regeneration
            // in Revit 2023 (seen live on 2026-12-04) even for a near-empty IFC.
            var options = new IFCImportOptions
            {
                Action = IFCImportAction.Open, Intent = IFCImportIntent.Parametric,
                AutoJoin = true, AutocorrectOffAxisLines = true
            };
            DateTime start = DateTime.Now;
            Document doc = app.OpenIFCDocument(ifc, options);
            if (doc == null) return PipeServer.Error("Revit could not open the IFC file: " + ifc);
            try
            {
                var counts = new Dictionary<string, object>();
                foreach (var c in Categories)
                    counts[c.Key] = new FilteredElementCollector(doc).OfCategory(c.Value).WhereElementIsNotElementType().GetElementCount();

                var generic = new List<object>();
                foreach (Element e in new FilteredElementCollector(doc).OfCategory(BuiltInCategory.OST_GenericModel).WhereElementIsNotElementType())
                {
                    if (generic.Count >= MaxListed) break;
                    generic.Add(new Dictionary<string, object>
                    {
                        { "revit_id", e.Id.IntegerValue }, { "name", e.Name },
                        { "ifc_class", IfcClass(e) }, { "element_key", Text(e, "ElementKey") }, { "step_id", Text(e, "StepId") }
                    });
                }

                doc.SaveAs(rvt, new SaveAsOptions { OverwriteExistingFile = true });
                return new Dictionary<string, object>
                {
                    { "ok", true }, { "rvt", rvt }, { "ifc", ifc },
                    { "revit_version", app.VersionNumber },
                    { "template", app.DefaultIFCProjectTemplate ?? "" },
                    { "category_table", app.ImportIFCCategoryTable ?? "" },
                    { "counts", counts }, { "generic_models", generic },
                    { "seconds", Math.Round((DateTime.Now - start).TotalSeconds, 1) }
                };
            }
            finally
            {
                doc.Close(false);
            }
        }

        private static string IfcClass(Element e)
        {
            string v = Text(e, BuiltInParameter.IFC_EXPORT_ELEMENT_AS);
            if (string.IsNullOrEmpty(v)) v = Text(e, "IfcExportAs");
            if (string.IsNullOrEmpty(v)) v = Text(e, "Export to IFC As");
            return v ?? "";
        }

        private static string Text(Element e, BuiltInParameter bip)
        {
            Parameter p = e.get_Parameter(bip);
            return p != null && p.HasValue ? p.AsString() ?? p.AsValueString() : null;
        }

        private static string Text(Element e, string name)
        {
            Parameter p = e.LookupParameter(name);
            return p != null && p.HasValue ? p.AsString() ?? p.AsValueString() : null;
        }
    }
}
