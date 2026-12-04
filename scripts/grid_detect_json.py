"""Run the vendored grid-detector and print its result dict as JSON on stdout.

Usage: grid_detect_json.py <pdf> [--scale N]
Exit 0 with {"ok": true, "result": {...}} or {"ok": false, "refused": true, "reason": "..."}.
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "vendor" / "grid-detector"))


def _jsonable(o):
    try:
        import numpy as np
        if isinstance(o, np.generic):
            return o.item()
        if isinstance(o, np.ndarray):
            return o.tolist()
    except ImportError:
        pass
    if isinstance(o, (set, tuple)):
        return list(o)
    return str(o)


def main() -> int:
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("pdf")
    ap.add_argument("--scale", type=int)
    args = ap.parse_args()

    import contextlib, io
    from grid_detector import detect  # noqa: E402

    buf = io.StringIO()
    try:
        with contextlib.redirect_stdout(buf):
            result = detect(args.pdf, show=False, verbose=False, scale=args.scale)
    except RuntimeError as exc:  # the detector refuses deliberately via RuntimeError
        print(json.dumps({"ok": False, "refused": True, "reason": str(exc)}))
        return 0
    print(json.dumps({"ok": True, "result": result}, default=_jsonable))
    return 0


if __name__ == "__main__":
    sys.exit(main())
