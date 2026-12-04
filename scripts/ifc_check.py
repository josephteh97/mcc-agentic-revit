"""Test-time IFC check with IfcOpenShell: schema validation, entity counts, and world-space
placements / body bounding boxes of building elements. Prints JSON.

Usage: ifc_check.py model.ifc
"""
import json
import sys

import ifcopenshell
import ifcopenshell.geom
import ifcopenshell.util.placement
import ifcopenshell.validate


class Collect:
    def __init__(self):
        self.errors = []

    def error(self, msg, *a):
        self.errors.append(str(msg) % a if a else str(msg))

    def warning(self, *a):
        pass

    def info(self, *a):
        pass

    def debug(self, *a):
        pass

    def exception(self, msg, *a):
        self.error(msg, *a)


def main():
    path = sys.argv[1]
    f = ifcopenshell.open(path)
    log = Collect()
    ifcopenshell.validate.validate(f, log, express_rules=True)

    counts = {}
    for cls in ("IfcProject", "IfcSite", "IfcBuilding", "IfcBuildingStorey", "IfcGrid", "IfcGridAxis", "IfcColumn",
                "IfcBeam", "IfcSlab", "IfcWall", "IfcColumnType", "IfcBeamType", "IfcSlabType", "IfcWallType",
                "IfcMaterial", "IfcPropertySet"):
        counts[cls] = len(f.by_type(cls, include_subtypes=False))

    settings = ifcopenshell.geom.settings()
    settings.set("use-world-coords", True)
    elements = {}
    for el in f.by_type("IfcBuildingElement"):
        m = ifcopenshell.util.placement.get_local_placement(el.ObjectPlacement)
        entry = {"class": el.is_a(), "origin": [float(m[0][3]), float(m[1][3]), float(m[2][3])]}
        try:
            shape = ifcopenshell.geom.create_shape(settings, el)
            v = shape.geometry.verts
            xs, ys, zs = v[0::3], v[1::3], v[2::3]
            # geometry is returned in metres regardless of the file's length unit
            entry["bbox_mm"] = [min(xs) * 1000, min(ys) * 1000, min(zs) * 1000, max(xs) * 1000, max(ys) * 1000, max(zs) * 1000]
        except Exception as ex:  # noqa: BLE001
            entry["geometry_error"] = str(ex)
        psets = {}
        for rel in el.IsDefinedBy:
            if rel.is_a("IfcRelDefinesByProperties"):
                pd = rel.RelatingPropertyDefinition
                psets[pd.Name] = {p.Name: p.NominalValue.wrappedValue for p in pd.HasProperties}
        entry["psets"] = psets
        storey = [r.RelatingStructure.Name for r in el.ContainedInStructure]
        entry["storey"] = storey[0] if storey else None
        types = [r.RelatingType.Name for r in el.IsTypedBy]
        entry["type"] = types[0] if types else None
        elements[el.Name] = entry

    print(json.dumps({"schema": f.schema, "errors": log.errors, "counts": counts, "elements": elements}))


if __name__ == "__main__":
    main()
