#!/usr/bin/env python3
"""The ONLY path that writes `"authority": "assist"` into a weights file (lane C2,
decision D5; spec docs/superpowers/specs/2026-11-09-ai-drive-design.md section 4).

Standard library only. FAILS CLOSED: if any condition of `gate.py --for assist` does not
hold, nothing is left on disk and the exit code is 1.

    python tools/nn/export_assist.py --dataset OUT/dataset.jsonl --manifest OUT/manifest.json \\
        --meta W.meta.json --weights W.json --threshold 0.93 --out OUT/my-model-v1-assist.json

What it does:
  1. copies the trained SHADOW weights file and adds `authority: "assist"` and
     `assist_threshold` (nothing else changes, so the forward pass is bit-identical);
  2. evaluates THAT file on the dataset (evaluate.evaluate): the report now carries the
     assist numbers at that threshold, and its weights_sha256 is the sha256 of the new file;
  3. writes the siblings the embedded-model gate wants next to it (<stem>.eval-report.json,
     <stem>.manifest.json, <stem>.meta.json -- the training metadata with weights_sha256
     updated, `derived_from_weights_sha256` pointing at the shadow file);
  4. runs gate.check_files_for("assist") on the result; on ANY failure it deletes what it
     wrote and says why.

Choose the threshold on the TRAIN side (evaluate.py prints a suggestion); the gate measures
it on the held-out sessions. Passing is still not permission to embed: a human reads the
manifest, and the model goes into models/ + CMake only through a reviewed change.
"""
from __future__ import annotations

import argparse
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import dataset as ds  # noqa: E402
import evaluate  # noqa: E402
import gate  # noqa: E402
import reference_forward as ref  # noqa: E402


def _write_json(path, doc):
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        json.dump(doc, fh, indent=1, sort_keys=True, allow_nan=False)
        fh.write("\n")


def export_assist(rows, shadow_weights_path, dataset_sha, manifest, meta, threshold, out_path):
    """Writes <out_path> and its three siblings; returns the list of failed gate
    conditions (empty = written and passing). On failure nothing is left on disk."""
    if not gate.valid_assist_threshold(threshold):
        return ["threshold %r is not a number in [%.1f, %.1f]"
                % (threshold, gate.ASSIST_MIN_THRESHOLD, gate.ASSIST_MAX_THRESHOLD)]
    with open(shadow_weights_path, "r", encoding="utf-8") as fh:
        doc = json.load(fh)
    if not isinstance(doc, dict) or doc.get("authority") not in (None, "shadow"):
        return ["the input weights file is not a shadow model (authority %r)"
                % (doc.get("authority") if isinstance(doc, dict) else None,)]
    model_id = doc.get("model")
    if not isinstance(model_id, str) or not model_id or model_id.startswith("untrained-") \
            or model_id.startswith("synthetic-"):
        return ["model id %r can never carry authority assist (untrained and synthetic models are shadow-only)"
                % (model_id,)]
    doc["authority"] = "assist"
    doc["assist_threshold"] = float(threshold)

    stem = out_path[:-5] if out_path.endswith(".json") else out_path
    sibling = {"report": stem + ".eval-report.json", "manifest": stem + ".manifest.json",
               "meta": stem + ".meta.json"}
    written = []

    def cleanup():
        for p in written:
            try:
                os.remove(p)
            except OSError:
                pass

    try:
        os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
        _write_json(out_path, doc)
        written.append(out_path)
        report = evaluate.evaluate(rows, ref.load_weights(out_path), out_path, dataset_sha)
        _write_json(sibling["report"], report)
        written.append(sibling["report"])
        _write_json(sibling["manifest"], manifest)
        written.append(sibling["manifest"])
        new_meta = dict(meta)
        new_meta["derived_from_weights_sha256"] = meta.get("weights_sha256")
        new_meta["weights_sha256"] = gate.sha256_file(out_path)
        new_meta["model"] = model_id
        _write_json(sibling["meta"], new_meta)
        written.append(sibling["meta"])
        fails = gate.check_files_for("assist", sibling["report"], out_path,
                                     sibling["manifest"], sibling["meta"])
    except Exception:
        cleanup()
        raise
    if fails:
        cleanup()
    return fails


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dataset", required=True, help="dataset.jsonl from dataset.py")
    ap.add_argument("--manifest", required=True, help="manifest.json from dataset.py")
    ap.add_argument("--meta", required=True, help="the training metadata written by train_mlp.py")
    ap.add_argument("--weights", required=True, help="the trained SHADOW weights file")
    ap.add_argument("--threshold", required=True, type=float, help="assist_threshold to write")
    ap.add_argument("--out", required=True, help="assist weights file to write (a .json path)")
    args = ap.parse_args(argv)
    try:
        rows = ds.read_rows(args.dataset)
        manifest = gate.load_json(args.manifest)
        meta = gate.load_json(args.meta)
    except (OSError, ValueError) as exc:
        print("cannot read an input (%s)" % exc, file=sys.stderr)
        return 2
    try:
        fails = export_assist(rows, args.weights, ds.sha256_file(args.dataset), manifest, meta,
                              args.threshold, args.out)
    except (OSError, ValueError) as exc:
        print("export failed (%s)" % exc, file=sys.stderr)
        return 2
    if fails:
        print("ASSIST EXPORT REFUSED (%d condition%s); nothing written:" % (len(fails), "" if len(fails) == 1 else "s"))
        for f in fails:
            print("  - " + f)
        return 1
    print("ASSIST EXPORT OK: %s (threshold %.4f) passed gate.py --for assist" % (args.out, args.threshold))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
