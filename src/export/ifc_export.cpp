#include "export/ifc_export.hpp"

#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <set>

#include "core/utf8.hpp"
#include "export/step_writer.hpp"

namespace mcc::exporter {

using namespace mcc::model;
using S = StepWriter;

namespace {

struct Ctx {
  StepWriter w;
  const Document& doc;
  std::string seed;  // project name, salts GlobalIds
  Id origin3 = 0, dir_z = 0, dir_x = 0, origin2 = 0, body = 0, footprint = 0;
  Id place2 = 0;  // shared profile Position: optional in IFC4, but Revit 2023's importer reports it as missing
  std::map<std::string, Id> storey_place, storey;  // by level name
  std::map<std::string, double> elevation;
  std::map<std::string, std::vector<Id>> contained;  // level -> products
  std::map<std::string, std::vector<Id>> by_material;
  std::map<std::string, std::pair<Id, std::vector<Id>>> by_type;  // type name -> (type entity, occurrences)
  std::map<std::string, int> counts;
  std::vector<std::string> warnings;

  std::string guid(const std::string& what) { return S::str(ifc_guid(seed + "|" + what)); }
  Id point3(double x, double y, double z) { return w.add("IFCCARTESIANPOINT", S::reals({x, y, z})); }
  Id point2(double x, double y) { return w.add("IFCCARTESIANPOINT", S::reals({x, y})); }
  Id dir3(double x, double y, double z) { return w.add("IFCDIRECTION", S::reals({x, y, z})); }
  Id dir2(double x, double y) { return w.add("IFCDIRECTION", S::reals({x, y})); }
  Id axis3(Id loc, Id axis = 0, Id ref = 0) {
    return w.add("IFCAXIS2PLACEMENT3D", std::format("{},{},{}", S::ref(loc), axis ? S::ref(axis) : S::null, ref ? S::ref(ref) : S::null));
  }
  Id local_placement(Id relative_to, Id axis) {
    return w.add("IFCLOCALPLACEMENT", std::format("{},{}", relative_to ? S::ref(relative_to) : S::null, S::ref(axis)));
  }
  Id body_shape(Id solid) {
    Id rep = w.add("IFCSHAPEREPRESENTATION", std::format("{},'Body','SweptSolid',{}", S::ref(body), S::refs({solid})));
    return w.add("IFCPRODUCTDEFINITIONSHAPE", std::format("$,$,{}", S::refs({rep})));
  }
};

const char* level_of(const Element& e) {
  if (auto* c = std::get_if<Column>(&e.data)) return c->base_level.c_str();
  if (auto* b = std::get_if<Beam>(&e.data)) return b->level.c_str();
  if (auto* s = std::get_if<Slab>(&e.data)) return s->level.c_str();
  if (auto* w = std::get_if<Wall>(&e.data)) return w->base_level.c_str();
  return "";
}

std::string evidence_text(const Provenance& p) {
  std::string out;
  for (const auto& e : p.evidence) {
    if (!out.empty()) out += "; ";
    out += e.sheet_id;
    if (!e.quote.empty()) out += ": \"" + e.quote + "\"";
    if (e.bbox) out += std::format(" @[{:.0f},{:.0f},{:.0f},{:.0f}]", (*e.bbox)[0], (*e.bbox)[1], (*e.bbox)[2], (*e.bbox)[3]);
    for (const auto& m : e.memory_ids) out += " mem:" + m;
    if (e.attachment_id) out += std::format(" screenshot:{}", e.attachment_id);
  }
  return out;
}

void add_psets(Ctx& c, Id product, const Element& e, const char* common_pset) {
  auto prop = [&](const char* name, const std::string& value) {
    return c.w.add("IFCPROPERTYSINGLEVALUE", std::format("'{}',$,{},$", name, value));
  };
  const auto& p = e.provenance;
  std::vector<Id> props = {prop("StepId", std::format("IFCIDENTIFIER({})", S::str(p.step_id))),
                           prop("ElementKey", std::format("IFCIDENTIFIER({})", S::str(e.key))),
                           prop("Confidence", std::format("IFCREAL({})", S::real(p.confidence))),
                           prop("Status", std::format("IFCLABEL({})", S::str(to_string(p.status)))),
                           prop("Evidence", std::format("IFCTEXT({})", S::str(evidence_text(p))))};
  std::string k = std::format("{}:{}", p.step_id, e.key);
  Id pset = c.w.add("IFCPROPERTYSET", std::format("{},$,'Pset_MCC_Agent',$,{}", c.guid("pset-agent:" + k), S::refs(props)));
  c.w.add("IFCRELDEFINESBYPROPERTIES", std::format("{},$,$,$,{},{}", c.guid("rel-pset-agent:" + k), S::refs({product}), S::ref(pset)));
  Id lb = prop("LoadBearing", "IFCBOOLEAN(.T.)");
  Id common = c.w.add("IFCPROPERTYSET", std::format("{},$,'{}',$,{}", c.guid(std::string("pset-common:") + k), common_pset, S::refs({lb})));
  c.w.add("IFCRELDEFINESBYPROPERTIES", std::format("{},$,$,$,{},{}", c.guid("rel-pset-common:" + k), S::refs({product}), S::ref(common)));
}

Id profile_for(Ctx& c, const ElementType& t, double depth_override_x = 0, double depth_override_y = 0) {
  const Profile& p = t.profile;
  if (!c.place2) c.place2 = c.w.add("IFCAXIS2PLACEMENT2D", std::format("{},$", S::ref(c.origin2)));
  if (p.kind == ProfileKind::Circle)
    return c.w.add("IFCCIRCLEPROFILEDEF", std::format(".AREA.,{},{},{}", S::str(t.name), S::ref(c.place2), S::real(p.diameter / 2)));
  double x = depth_override_x ? depth_override_x : p.width, y = depth_override_y ? depth_override_y : p.depth;
  return c.w.add("IFCRECTANGLEPROFILEDEF", std::format(".AREA.,{},{},{},{}", S::str(t.name), S::ref(c.place2), S::real(x), S::real(y)));
}

// Registers the product under its type (creating the IfcXxxType on first use), storey and material.
void attach(Ctx& c, Id product, const Element& e, const ElementType& t, const char* type_class, const char* predefined) {
  auto& entry = c.by_type[t.name];
  if (!entry.first) {
    entry.first = c.w.add(type_class, std::format("{},$,{},$,$,$,$,$,$,{}", c.guid(std::string("type:") + t.name), S::str(t.name), predefined));
    ++c.counts[type_class];
  }
  entry.second.push_back(product);
  c.by_material[t.material.empty() ? "Concrete" : t.material].push_back(product);
  c.contained[level_of(e)].push_back(product);
}

std::string name_for(const Element& e, const char* fallback) {
  return S::str(e.key.empty() ? fallback : e.key);
}

}  // namespace

IfcExportResult export_ifc(const Document& doc, const IfcExportOptions& opts) {
  Ctx c{.doc = doc, .seed = opts.project_name};
  auto& w = c.w;

  // ---- units and contexts ----
  Id len_unit = w.add("IFCSIUNIT", "*,.LENGTHUNIT.,.MILLI.,.METRE.");
  Id area = w.add("IFCSIUNIT", "*,.AREAUNIT.,$,.SQUARE_METRE.");
  Id vol = w.add("IFCSIUNIT", "*,.VOLUMEUNIT.,$,.CUBIC_METRE.");
  Id ang = w.add("IFCSIUNIT", "*,.PLANEANGLEUNIT.,$,.RADIAN.");
  Id units = w.add("IFCUNITASSIGNMENT", S::refs({len_unit, area, vol, ang}));
  c.origin3 = c.point3(0, 0, 0);
  c.dir_z = c.dir3(0, 0, 1);
  c.dir_x = c.dir3(1, 0, 0);
  c.origin2 = c.point2(0, 0);
  Id wcs = c.axis3(c.origin3, c.dir_z, c.dir_x);
  Id north = c.dir2(0, 1);
  Id model_ctx = w.add("IFCGEOMETRICREPRESENTATIONCONTEXT", std::format("$,'Model',3,1.E-05,{},{}", S::ref(wcs), S::ref(north)));
  c.body = w.add("IFCGEOMETRICREPRESENTATIONSUBCONTEXT", std::format("'Body','Model',*,*,*,*,{},$,.MODEL_VIEW.,$", S::ref(model_ctx)));
  c.footprint = w.add("IFCGEOMETRICREPRESENTATIONSUBCONTEXT", std::format("'FootPrint','Model',*,*,*,*,{},$,.MODEL_VIEW.,$", S::ref(model_ctx)));

  // ---- spatial structure ----
  Id project = w.add("IFCPROJECT", std::format("{},$,{},$,$,$,$,{},{}", c.guid("project"), S::str(opts.project_name), S::refs({model_ctx}), S::ref(units)));
  Id site_pl = c.local_placement(0, c.axis3(c.origin3));
  Id site = w.add("IFCSITE", std::format("{},$,'Site',$,$,{},$,$,.ELEMENT.,$,$,$,$,$", c.guid("site"), S::ref(site_pl)));
  Id bldg_pl = c.local_placement(site_pl, c.axis3(c.origin3));
  Id building = w.add("IFCBUILDING", std::format("{},$,'Building',$,$,{},$,$,.ELEMENT.,$,$,$", c.guid("building"), S::ref(bldg_pl)));
  w.add("IFCRELAGGREGATES", std::format("{},$,$,$,{},{}", c.guid("rel-project-site"), S::ref(project), S::refs({site})));
  w.add("IFCRELAGGREGATES", std::format("{},$,$,$,{},{}", c.guid("rel-site-building"), S::ref(site), S::refs({building})));

  std::vector<std::pair<double, const Level*>> levels;
  for (const Element* e : doc.elements(Category::Level)) {
    const auto& l = std::get<Level>(e->data);
    levels.push_back({l.elevation, &l});
  }
  std::sort(levels.begin(), levels.end(), [](auto& a, auto& b) { return a.first < b.first; });
  std::vector<Id> storeys;
  for (const auto& [z, l] : levels) {
    Id pl = c.local_placement(bldg_pl, c.axis3(c.point3(0, 0, z)));
    Id st = w.add("IFCBUILDINGSTOREY", std::format("{},$,{},$,$,{},$,$,.ELEMENT.,{}", c.guid("storey:" + l->name), S::str(l->name), S::ref(pl), S::real(z)));
    c.storey_place[l->name] = pl;
    c.storey[l->name] = st;
    c.elevation[l->name] = z;
    storeys.push_back(st);
  }
  c.counts["IfcBuildingStorey"] = int(storeys.size());
  if (!storeys.empty())
    w.add("IFCRELAGGREGATES", std::format("{},$,$,$,{},{}", c.guid("rel-building-storeys"), S::ref(building), S::refs(storeys)));
  else
    c.warnings.push_back("model has no levels: elements cannot be placed in storeys");

  // ---- grid ----
  {
    std::vector<Id> u_axes, v_axes, curves;
    for (const Element* e : doc.elements(Category::Grid)) {
      const auto& g = std::get<Grid>(e->data);
      Id poly = w.add("IFCPOLYLINE", S::refs({c.point2(g.start.x, g.start.y), c.point2(g.end.x, g.end.y)}));
      Id axis = w.add("IFCGRIDAXIS", std::format("{},{},.T.", S::str(g.label), S::ref(poly)));
      curves.push_back(poly);
      // U axes run along Y (constant x), V axes along X (constant y).
      (std::abs(g.end.y - g.start.y) >= std::abs(g.end.x - g.start.x) ? u_axes : v_axes).push_back(axis);
    }
    if (!u_axes.empty() && !v_axes.empty() && !levels.empty()) {
      const std::string& ground = levels.front().second->name;
      Id pl = c.local_placement(c.storey_place[ground], c.axis3(c.origin3));
      Id set = w.add("IFCGEOMETRICCURVESET", S::refs(curves));
      Id rep = w.add("IFCSHAPEREPRESENTATION", std::format("{},'FootPrint','GeometricCurveSet',{}", S::ref(c.footprint), S::refs({set})));
      Id shape = w.add("IFCPRODUCTDEFINITIONSHAPE", std::format("$,$,{}", S::refs({rep})));
      Id grid = w.add("IFCGRID", std::format("{},$,'Grid',$,$,{},{},{},{},$,.RECTANGULAR.", c.guid("grid"), S::ref(pl), S::ref(shape),
                                             S::refs(u_axes), S::refs(v_axes)));
      c.contained[ground].push_back(grid);
      c.counts["IfcGrid"] = 1;
      c.counts["IfcGridAxis"] = int(u_axes.size() + v_axes.size());
    } else if (!u_axes.empty() || !v_axes.empty()) {
      c.warnings.push_back("grid not exported: IFC needs grid axes in two directions and at least one level");
    }
  }

  // ---- elements ----
  for (const Element* e : doc.elements()) {
    const std::string key = e->provenance.step_id + ":" + e->key;
    try {
      if (const auto* col = std::get_if<Column>(&e->data)) {
        const ElementType& t = *doc.find_type(col->type);
        double h = c.elevation.at(col->top_level) - c.elevation.at(col->base_level);
        double r = col->rotation_deg * 3.14159265358979323846 / 180.0;
        Id pl = c.local_placement(c.storey_place.at(col->base_level),
                                  c.axis3(c.point3(col->position.x, col->position.y, 0), c.dir_z, c.dir3(std::cos(r), std::sin(r), 0)));
        Id solid = w.add("IFCEXTRUDEDAREASOLID", std::format("{},{},{},{}", S::ref(profile_for(c, t)), S::ref(c.axis3(c.origin3)), S::ref(c.dir_z), S::real(h)));
        Id p = w.add("IFCCOLUMN", std::format("{},$,{},$,{},{},{},$,.COLUMN.", c.guid("el:" + key), name_for(*e, "Column"), S::str(t.name), S::ref(pl), S::ref(c.body_shape(solid))));
        attach(c, p, *e, t, "IFCCOLUMNTYPE", ".COLUMN.");
        add_psets(c, p, *e, "Pset_ColumnCommon");
        ++c.counts["IfcColumn"];
      } else if (const auto* b = std::get_if<Beam>(&e->data)) {
        const ElementType& t = *doc.find_type(b->type);
        double dx = b->end.x - b->start.x, dy = b->end.y - b->start.y, span = std::hypot(dx, dy);
        bool circle = t.profile.kind == ProfileKind::Circle;
        double depth = circle ? t.profile.diameter : t.profile.depth;
        Id pl = c.local_placement(c.storey_place.at(b->level), c.axis3(c.point3(b->start.x, b->start.y, b->top_offset)));
        // Solid frame: Z along the beam, X up, so the profile's XDim is the beam depth and YDim its width.
        Id pos = c.axis3(c.point3(0, 0, -depth / 2), c.dir3(dx / span, dy / span, 0), c.dir_z);
        Id prof = circle ? profile_for(c, t) : profile_for(c, t, t.profile.depth, t.profile.width);
        Id solid = w.add("IFCEXTRUDEDAREASOLID", std::format("{},{},{},{}", S::ref(prof), S::ref(pos), S::ref(c.dir_z), S::real(span)));
        Id p = w.add("IFCBEAM", std::format("{},$,{},$,{},{},{},$,.BEAM.", c.guid("el:" + key), name_for(*e, "Beam"), S::str(t.name), S::ref(pl), S::ref(c.body_shape(solid))));
        attach(c, p, *e, t, "IFCBEAMTYPE", ".BEAM.");
        add_psets(c, p, *e, "Pset_BeamCommon");
        ++c.counts["IfcBeam"];
      } else if (const auto* s = std::get_if<Slab>(&e->data)) {
        const ElementType& t = *doc.find_type(s->type);
        std::vector<Id> pts;
        for (const auto& v : s->boundary) pts.push_back(c.point2(v.x, v.y));
        pts.push_back(pts.front());  // closed polyline
        Id poly = w.add("IFCPOLYLINE", S::refs(pts));
        Id prof = w.add("IFCARBITRARYCLOSEDPROFILEDEF", std::format(".AREA.,{},{}", S::str(t.name), S::ref(poly)));
        Id pl = c.local_placement(c.storey_place.at(s->level), c.axis3(c.origin3));
        Id pos = c.axis3(c.point3(0, 0, -t.profile.thickness));  // slab top at the level
        Id solid = w.add("IFCEXTRUDEDAREASOLID", std::format("{},{},{},{}", S::ref(prof), S::ref(pos), S::ref(c.dir_z), S::real(t.profile.thickness)));
        Id p = w.add("IFCSLAB", std::format("{},$,{},$,{},{},{},$,.FLOOR.", c.guid("el:" + key), name_for(*e, "Slab"), S::str(t.name), S::ref(pl), S::ref(c.body_shape(solid))));
        attach(c, p, *e, t, "IFCSLABTYPE", ".FLOOR.");
        add_psets(c, p, *e, "Pset_SlabCommon");
        ++c.counts["IfcSlab"];
      } else if (const auto* wl = std::get_if<Wall>(&e->data)) {
        const ElementType& t = *doc.find_type(wl->type);
        double dx = wl->end.x - wl->start.x, dy = wl->end.y - wl->start.y, span = std::hypot(dx, dy);
        double h = c.elevation.at(wl->top_level) - c.elevation.at(wl->base_level);
        Id pl = c.local_placement(c.storey_place.at(wl->base_level),
                                  c.axis3(c.point3(wl->start.x, wl->start.y, 0), c.dir_z, c.dir3(dx / span, dy / span, 0)));
        Id ppos = w.add("IFCAXIS2PLACEMENT2D", std::format("{},$", S::ref(c.point2(span / 2, 0))));
        Id prof = w.add("IFCRECTANGLEPROFILEDEF", std::format(".AREA.,{},{},{},{}", S::str(t.name), S::ref(ppos), S::real(span), S::real(t.profile.thickness)));
        Id solid = w.add("IFCEXTRUDEDAREASOLID", std::format("{},{},{},{}", S::ref(prof), S::ref(c.axis3(c.origin3)), S::ref(c.dir_z), S::real(h)));
        Id p = w.add("IFCWALL", std::format("{},$,{},$,{},{},{},$,.SOLIDWALL.", c.guid("el:" + key), name_for(*e, "Wall"), S::str(t.name), S::ref(pl), S::ref(c.body_shape(solid))));
        attach(c, p, *e, t, "IFCWALLTYPE", ".SOLIDWALL.");
        add_psets(c, p, *e, "Pset_WallCommon");
        ++c.counts["IfcWall"];
      }
    } catch (const std::exception& ex) {
      c.warnings.push_back(std::format("element {} ({}) skipped: {}", e->id, e->key, ex.what()));
    }
  }

  // ---- relationships ----
  for (const auto& [name, t] : c.by_type)
    w.add("IFCRELDEFINESBYTYPE", std::format("{},$,$,$,{},{}", c.guid("rel-type:" + name), S::refs(t.second), S::ref(t.first)));
  for (const auto& [name, products] : c.by_material) {
    Id mat = w.add("IFCMATERIAL", std::format("{},$,$", S::str(name)));
    w.add("IFCRELASSOCIATESMATERIAL", std::format("{},$,$,$,{},{}", c.guid("rel-material:" + name), S::refs(products), S::ref(mat)));
    ++c.counts["IfcMaterial"];
  }
  for (const auto& [level, products] : c.contained) {
    if (!c.storey.contains(level)) continue;
    w.add("IFCRELCONTAINEDINSPATIALSTRUCTURE",
          std::format("{},$,$,$,{},{}", c.guid("rel-contained:" + level), S::refs(products), S::ref(c.storey.at(level))));
  }

  std::string ts = opts.timestamp;
  if (ts.empty()) ts = std::format("{:%Y-%m-%dT%H:%M:%S}", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
  IfcExportResult r;
  r.text = step_file(w.data(), opts.file_name, ts, opts.app_version);
  r.counts = std::move(c.counts);
  r.warnings = std::move(c.warnings);
  return r;
}

IfcExportResult export_ifc_file(const Document& doc, const std::filesystem::path& path, IfcExportOptions opts) {
  if (opts.file_name == "model.ifc") opts.file_name = core::to_utf8(path.filename());
  IfcExportResult r = export_ifc(doc, opts);
  if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
  std::ofstream f(path, std::ios::binary);
  if (!f) throw std::runtime_error("cannot write " + core::to_utf8(path));
  f << r.text;
  if (!f) throw std::runtime_error("write failed: " + core::to_utf8(path));
  return r;
}

}  // namespace mcc::exporter
