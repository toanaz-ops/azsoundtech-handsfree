#!/usr/bin/env python3
"""Tests for the lane C1c offline pipeline: tools/nn/{dataset,evaluate,gate,
check_embedded_models,slim_log,train_mlp}.py.

Standard library only; the cases that train (numpy) skip themselves when numpy
is missing, so a CI runner without it still runs everything else.

    python tests/test_nn_pipeline.py
"""
import contextlib
import copy
import io
import json
import math
import os
import random
import re
import shutil
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
NN = os.path.join(ROOT, "tools", "nn")
FIX = os.path.join(ROOT, "tests", "fixtures")
sys.path.insert(0, NN)
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.dont_write_bytecode = True

import check_embedded_models  # noqa: E402
import dataset as ds  # noqa: E402
import evaluate  # noqa: E402
import gate  # noqa: E402
import logstats  # noqa: E402
import reference_forward as ref  # noqa: E402
import slim_log  # noqa: E402

try:
    import numpy  # noqa: F401
    HAVE_NUMPY = True
except ImportError:
    HAVE_NUMPY = False

SYN_DIR = os.path.join(NN, "models")
SYN_WEIGHTS = os.path.join(SYN_DIR, "synthetic-bootstrap-v0.json")
SYN_REPORT = os.path.join(SYN_DIR, "synthetic-bootstrap-v0.eval-report.json")
SYN_MANIFEST = os.path.join(SYN_DIR, "synthetic-bootstrap-v0.manifest.json")
SYN_META = os.path.join(SYN_DIR, "synthetic-bootstrap-v0.meta.json")
SYN_LOGS = os.path.join(NN, "data", "synthetic-bootstrap-v0")
BIN_HZ = 23.4375
# What a genuine 1.5.x session_start carries (MainComponent::sessionHeader), reduced.
REAL_HEADER = {"ev": "session_start", "t": 0, "log_schema": 3, "app_version": "1.5.1",
               "os": "Windows 11", "device": "Fake ASIO", "sample_rate": 48000, "buffer_size": 512}


def read_json(path):
    with open(path, "r", encoding="utf-8") as fh:
        return json.load(fh)


def write_json(path, doc):
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        json.dump(doc, fh)


class TempDirCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="nn_pipeline_")
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)


# ---------------------------------------------------------------------------
class DatasetFromFixture(TempDirCase):
    def test_rows_labels_drops_and_candidates(self):
        m = ds.build_dataset([os.path.join(FIX, "session-nn-dataset.jsonl")], self.tmp)
        rows = ds.read_rows(os.path.join(self.tmp, "dataset.jsonl"))
        self.assertEqual([(r["label"], round(r["raw"]["hz"], 1)) for r in rows],
                         [(1, 1007.8), (0, 2437.5), (1, 500.0)])
        self.assertEqual(m["dropped"], {"no_ctx": 1, "no_verdict": 1, "non_finite": 1, "origin_preset": 1})
        self.assertEqual(m["unparsable_lines"], 1)
        self.assertEqual((m["label1"], m["label0"], m["candidates"]), (2, 1, 1))
        self.assertEqual(m["sources"], {"real": 3})
        self.assertEqual(m["dataset_sha256"], ds.sha256_file(os.path.join(self.tmp, "dataset.jsonl")))
        # candidates are exported separately and unlabelled
        cands = ds.read_rows(os.path.join(self.tmp, "candidates.jsonl"))
        self.assertEqual(len(cands), 1)
        self.assertIsNone(cands[0]["label"])
        self.assertEqual(cands[0]["nn_score"], 0.427)
        # the dataset never contains a candidate
        self.assertTrue(all(r["label"] in (0, 1) for r in rows))

    def test_mono_row_has_no_other_lane_and_stereo_row_has(self):
        ds.build_dataset([os.path.join(FIX, "session-nn-dataset.jsonl")], self.tmp)
        rows = ds.read_rows(os.path.join(self.tmp, "dataset.jsonl"))
        self.assertFalse(rows[0]["raw"]["hasOtherLane"])
        self.assertEqual(rows[0]["raw"]["lrRatio"], 0.0)
        self.assertEqual(rows[0]["features"][7:9], [0.0, 0.0])
        self.assertTrue(rows[1]["raw"]["hasOtherLane"])
        self.assertAlmostEqual(rows[1]["raw"]["lrRatio"], 2.5)
        self.assertEqual(rows[1]["features"][7], 1.0)
        self.assertAlmostEqual(rows[1]["features"][8], math.log10(2.5))

    def test_features_come_from_the_shared_reference_code(self):
        ds.build_dataset([os.path.join(FIX, "session-nn-dataset.jsonl")], self.tmp)
        for r in ds.read_rows(os.path.join(self.tmp, "dataset.jsonl")):
            for a, b in zip(r["features"], ref.raw_features(r["raw"])):
                self.assertAlmostEqual(a, b, delta=1e-9 * max(1.0, abs(b)))
            self.assertEqual(len(r["features"]), 16)

    def test_same_input_same_bytes(self):
        a, b = os.path.join(self.tmp, "a"), os.path.join(self.tmp, "b")
        ma = ds.build_dataset([os.path.join(FIX, "session-nn-dataset.jsonl")], a)
        mb = ds.build_dataset([os.path.join(FIX, "session-nn-dataset.jsonl")], b)
        self.assertEqual(ma["dataset_sha256"], mb["dataset_sha256"])

    def test_hand_written_fixtures_that_cannot_be_rebuilt_are_dropped_not_invented(self):
        # session-sample.jsonl is schema 1 (no rise_ratio); session-nn-shadow.jsonl has no ctx.
        m = ds.build_dataset([os.path.join(FIX, "session-sample.jsonl"),
                              os.path.join(FIX, "session-nn-shadow.jsonl")], self.tmp)
        self.assertEqual(m["rows"], 0)
        self.assertIn("missing_field:rise_ratio", m["dropped"])
        self.assertIn("no_ctx", m["dropped"])


class DatasetSchema4Authors(TempDirCase):
    """Log schema 4: a row is what the detector did by itself (author absent or
    "detector"); placements authored by network / llm / human are counted apart."""

    FIXTURE = os.path.join(FIX, "session-schema4-authors.jsonl")

    def test_only_detector_authored_placements_become_rows(self):
        m = ds.build_dataset([self.FIXTURE], self.tmp)
        rows = ds.read_rows(os.path.join(self.tmp, "dataset.jsonl"))
        # nid 1 (detector, good) is a row. nid 2 is network-authored BUT carries
        # nn_assist "depth": the detector chose it, the network only deepened it (lane C2,
        # decision D8), so it is kept and tagged. nid 3 (llm, false) is skipped for its
        # author; nid 4 is a manual-origin notch.
        self.assertEqual([(r["label"], round(r["raw"]["hz"], 1), bool(r.get("nn_assist"))) for r in rows],
                         [(1, 1007.8, False), (1, 937.5, True)])
        self.assertEqual(m["skipped_other_author"], 1)
        self.assertEqual(m["sessions"][0]["skipped_other_author"], 1)
        self.assertEqual(m["nn_assist_rows"], 1)
        self.assertEqual(m["dropped"], {"origin_manual": 1})
        self.assertEqual(m["sources"], {"synthetic": 2})

    def test_the_skip_count_is_not_a_drop_reason_and_old_logs_report_zero(self):
        m = ds.build_dataset([os.path.join(FIX, "session-nn-dataset.jsonl")], self.tmp)
        self.assertEqual(m["skipped_other_author"], 0)
        self.assertEqual(m["dropped"], {"no_ctx": 1, "no_verdict": 1, "non_finite": 1, "origin_preset": 1})

    def test_unlabelled_other_author_placement_is_not_counted_as_skipped_row(self):
        events, _ = ds.load_events(self.FIXTURE)
        events = [e for e in events if not (e.get("ev") == "verdict" and e.get("index") in (1, 2))]
        rows, _, stats = ds.build_session(events, "sx")
        self.assertEqual(len(rows), 1)
        self.assertEqual(stats["skipped_other_author"], 0)
        self.assertEqual(stats["dropped"], {"no_verdict": 2, "origin_manual": 1})

    def test_cli_prints_the_skip_line(self):
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(ds.main(["--out", self.tmp, self.FIXTURE]), 0)
        self.assertIn("skipped (placement authored by network / llm / human) 1", out.getvalue())

    def test_committed_synthetic_dataset_hash_is_untouched(self):
        # The synthetic bootstrap logs carry no `author`: rebuilding them with the
        # schema-4 aware builder must give the byte-identical dataset.
        logs = sorted(os.path.join(SYN_LOGS, f) for f in os.listdir(SYN_LOGS) if f.endswith(".jsonl"))
        self.assertTrue(logs)
        m = ds.build_dataset(logs, self.tmp)
        self.assertEqual(m["dataset_sha256"], read_json(SYN_MANIFEST)["dataset_sha256"])
        self.assertEqual(m["skipped_other_author"], 0)


class VerdictJoinEqualsLogstats(TempDirCase):
    def labelled_by_logstats(self, path):
        events, _ = ds.load_events(path)
        s = logstats.summarise(events)
        return [(round(n["hz"], 3), 1 if n["verdict"] == "good" else 0)
                for n in s["notches"] if n["origin"] == "detector" and n["verdict"] in ("good", "false")]

    def test_join_matches_logstats_on_every_fixture(self):
        for name in ("session-nn-dataset.jsonl", "session-sample.jsonl", "session-superseded.jsonl",
                     "session-nn-shadow.jsonl", "session-candidates.jsonl"):
            path = os.path.join(FIX, name)
            events, _ = ds.load_events(path)
            # count verdict joins directly, without the ctx requirement
            joined = 0
            summary = logstats.summarise(events)
            for n in summary["notches"]:
                if n["origin"] == "detector" and n["verdict"] in ("good", "false"):
                    joined += 1
            _, _, stats = ds.build_session(events, "x")
            labelled = stats["rows"] + sum(v for k, v in stats["dropped"].items() if k not in
                                           ("no_verdict",) and not k.startswith("origin_"))
            self.assertEqual(labelled, joined, name)

    def test_labelled_rows_equal_logstats_labels_on_the_fixture(self):
        path = os.path.join(FIX, "session-nn-dataset.jsonl")
        ds.build_dataset([path], self.tmp)
        rows = ds.read_rows(os.path.join(self.tmp, "dataset.jsonl"))
        theirs = self.labelled_by_logstats(path)
        mine = [(round(r["raw"]["hz"], 3), r["label"]) for r in rows]
        # logstats also counts the notches this builder had to drop (NaN, no ctx)
        for pair in mine:
            self.assertIn(pair, theirs)
        self.assertEqual(len(theirs) - len(mine), 2)      # E (NaN) and G (no ctx)

    def test_a_superseded_notch_keeps_no_verdict(self):
        events, _ = ds.load_events(os.path.join(FIX, "session-nn-dataset.jsonl"))
        _, _, stats = ds.build_session(events, "x")
        self.assertEqual(stats["dropped"]["no_verdict"], 1)    # notch C, closed by D's Set
        s = logstats.summarise(events)
        self.assertEqual(s["superseded"], 1)


# ---------------------------------------------------------------------------
def make_full_log_line(raw, bin_index, hz, now_len=1025, stereo=None):
    """A real-shaped notch_set line: ctx.now is the WHOLE spectrum."""
    now = [0.01 + 0.0001 * (i % 7) for i in range(now_len)]
    for k in range(11):
        i = bin_index + k - 5
        if 0 <= i < now_len:
            now[i] = raw["nearMags"][k]
    e = {"ev": "notch_set", "t": 1000.0, "slot": 0, "lane": 0, "index": 0, "hz": hz, "q": 30,
         "depth_db": -6, "origin": "detector", "confirmed_lane": 0, "score": 0.9,
         "peakiness": raw["peakiness"], "p_norm": raw["pNorm"], "rise": raw["rNorm"],
         "novelty": raw["mNorm"], "penalty": raw["penalty"], "asymmetry": 1, "persist_needed": 3,
         "thr": 10, "rise_ratio": raw["riseRatio"],
         "ctx": {"bins": now_len, "bin_hz": BIN_HZ, "now": now, "ref": now, "ref_age_ms": 100.0}}
    if raw["hasOtherLane"]:
        e["lr_ratio"] = raw["lrRatio"]
        e["ctx"]["other_lane_now"] = now
    return e


class RebuildFromSpectrum(TempDirCase):
    def raw(self, has_other=False):
        return {"hz": 0.0, "peakiness": 18.5, "pNorm": 0.8, "rNorm": 0.9, "riseRatio": 2.5,
                "mNorm": 0.7, "penalty": 1.0, "hasOtherLane": has_other,
                "lrRatio": 3.0 if has_other else 0.0,
                "nearMags": [0.02, 0.03, 0.05, 0.1, 0.4, 5.0, 0.5, 0.12, 0.06, 0.03, 0.02]}

    def write_log(self, events, name="session-t.jsonl"):
        p = os.path.join(self.tmp, name)
        with open(p, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(json.dumps(REAL_HEADER) + "\n")
            for e in events:
                fh.write(json.dumps(e) + "\n")
        return p

    def rows_of(self, events):
        p = self.write_log(events + [{"ev": "verdict", "t": 2000.0, "slot": 0, "lane": 0,
                                      "index": 0, "verdict": "good"}])
        out = os.path.join(self.tmp, "out")
        m = ds.build_dataset([p], out)
        return m, ds.read_rows(os.path.join(out, "dataset.jsonl"))

    def test_near_mags_are_the_eleven_bins_around_lround_hz_over_bin_hz(self):
        for b in (6, 43, 500, 1018):
            for has_other in (False, True):
                raw = self.raw(has_other)
                hz = (b + 0.31) * BIN_HZ            # sub-bin offset, as the analyser adds one
                raw["hz"] = hz
                e = make_full_log_line(raw, b, hz)
                m, rows = self.rows_of([e])
                self.assertEqual(len(rows), 1, (b, m["dropped"]))
                self.assertEqual(rows[0]["raw"]["nearMags"], raw["nearMags"])
                self.assertEqual(rows[0]["raw"]["hasOtherLane"], has_other)
                self.assertEqual(rows[0]["raw"]["hz"], hz)

    def test_off_spectrum_neighbours_are_zero_like_the_app(self):
        for b, expect in ((0, [0, 0, 0, 0, 0]), (2, [0, 0, 0]), (1024, [])):
            raw = self.raw()
            raw["nearMags"] = [0.5] * 11
            hz = b * BIN_HZ
            raw["hz"] = hz
            e = make_full_log_line(raw, b, hz)
            _, rows = self.rows_of([e])
            near = rows[0]["raw"]["nearMags"]
            # indices of near[] that fall outside 0..1024
            for k in range(11):
                i = b + k - 5
                if i < 0 or i >= 1025:
                    self.assertEqual(near[k], 0.0, (b, k))
                else:
                    self.assertEqual(near[k], 0.5, (b, k))

    def test_wrong_length_or_out_of_range_is_dropped_with_a_reason(self):
        raw = self.raw()
        hz = 43 * BIN_HZ
        raw["hz"] = hz
        good = make_full_log_line(raw, 43, hz)
        short = copy.deepcopy(good)
        short["ctx"]["now"] = short["ctx"]["now"][:500]
        far = copy.deepcopy(good)
        far["hz"] = 1.0e6
        nothing = copy.deepcopy(good)
        del nothing["ctx"]["now"]
        m, rows = self.rows_of([short])
        self.assertEqual((len(rows), m["dropped"]), (0, {"ctx_now_wrong_length": 1}))
        m, rows = self.rows_of([far])
        self.assertEqual((len(rows), m["dropped"]), (0, {"bin_outside_spectrum": 1}))
        m, rows = self.rows_of([nothing])
        self.assertEqual((len(rows), m["dropped"]), (0, {"no_ctx_now": 1}))

    def test_missing_and_non_numeric_fields_are_named(self):
        raw = self.raw()
        hz = 43 * BIN_HZ
        raw["hz"] = hz
        for key in ("peakiness", "p_norm", "rise", "novelty", "penalty", "rise_ratio"):
            e = make_full_log_line(raw, 43, hz)
            del e[key]
            m, rows = self.rows_of([e])
            self.assertEqual(m["dropped"], {"missing_field:" + key: 1}, key)
            e = make_full_log_line(raw, 43, hz)
            e[key] = "high"
            m, rows = self.rows_of([e])
            self.assertEqual(m["dropped"], {"non_numeric:" + key: 1}, key)

    def test_non_finite_values_are_dropped(self):
        raw = self.raw()
        hz = 43 * BIN_HZ
        raw["hz"] = hz
        for key in ("peakiness", "rise_ratio", "hz"):
            e = make_full_log_line(raw, 43, hz)
            e[key] = float("inf") if key != "hz" else float("nan")
            m, rows = self.rows_of([e])
            self.assertEqual(rows, [], key)
            self.assertEqual(sum(m["dropped"].values()), 1, key)
        e = make_full_log_line(raw, 43, hz)
        e["ctx"]["now"][43] = float("nan")
        m, rows = self.rows_of([e])
        self.assertEqual((rows, m["dropped"]), ([], {"non_finite": 1}))

    def test_slimmed_log_gives_identical_rows(self):
        raw = self.raw(True)
        events = []
        for i, b in enumerate((3, 43, 700, 1020)):
            r = copy.deepcopy(raw)
            hz = (b - 0.2) * BIN_HZ
            r["hz"] = hz
            e = make_full_log_line(r, b, hz)
            e["lane"] = 0
            e["index"] = i
            e["t"] = 1000.0 * (i + 1)
            events += [e, {"ev": "verdict", "t": 1000.0 * (i + 1) + 500, "slot": 0, "lane": 0,
                           "index": i, "verdict": "good" if i % 2 else "false"}]
        full = self.write_log(events, "session-full.jsonl")
        slim = os.path.join(self.tmp, "session-slim.jsonl")
        with contextlib.redirect_stdout(io.StringIO()):
            slim_log.main([full, slim])
        self.assertLess(os.path.getsize(slim), os.path.getsize(full) / 5)
        a = ds.build_dataset([full], os.path.join(self.tmp, "a"))
        b = ds.build_dataset([slim], os.path.join(self.tmp, "b"))
        ra = ds.read_rows(os.path.join(self.tmp, "a", "dataset.jsonl"))
        rb = ds.read_rows(os.path.join(self.tmp, "b", "dataset.jsonl"))
        self.assertEqual(a["rows"], 4)
        for x, y in zip(ra, rb):
            x["session_id"] = y["session_id"] = "s"
        self.assertEqual(ra, rb)

    def test_a_log_without_session_start_is_unknown_not_real(self):
        raw = self.raw()
        hz = 43 * BIN_HZ
        raw["hz"] = hz
        p = os.path.join(self.tmp, "session-nohead.jsonl")
        with open(p, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(json.dumps(make_full_log_line(raw, 43, hz)) + "\n")
            fh.write(json.dumps({"ev": "verdict", "t": 2000.0, "slot": 0, "lane": 0, "index": 0,
                                 "verdict": "good"}) + "\n")
        m = ds.build_dataset([p], os.path.join(self.tmp, "o"))
        self.assertEqual(m["sources"], {"unknown": 1})

    def test_a_genuine_app_header_is_real(self):
        raw = self.raw()
        hz = 43 * BIN_HZ
        raw["hz"] = hz
        _, rows = self.rows_of([make_full_log_line(raw, 43, hz)])
        self.assertEqual(rows[0]["source"], "real")
        events, _ = ds.load_events(os.path.join(FIX, "session-nn-dataset.jsonl"))
        self.assertEqual(ds.classify_provenance(events), "real")

    def test_unknown_source_never_passes_as_real(self):
        raw = self.raw()
        hz = 43 * BIN_HZ
        raw["hz"] = hz
        p = os.path.join(self.tmp, "session-x.jsonl")
        with open(p, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(json.dumps({"ev": "session_start", "t": 0, "source": "reel"}) + "\n")
            fh.write(json.dumps(make_full_log_line(raw, 43, hz)) + "\n")
            fh.write(json.dumps({"ev": "verdict", "t": 2000.0, "slot": 0, "lane": 0, "index": 0,
                                 "verdict": "good"}) + "\n")
        m = ds.build_dataset([p], os.path.join(self.tmp, "o"))
        self.assertEqual(m["sources"], {"unknown": 1})


class FeaturesMatchTheCppParityFixture(unittest.TestCase):
    """The stored parity fixture holds scores the C++ test reproduces to 1e-5.
    Recomputing them from ds-style features with an INDEPENDENT forward pass pins
    the Python feature table to the C++ one."""

    def test_python_features_reproduce_the_cpp_pinned_scores(self):
        w = read_json(os.path.join(FIX, "classifier-fixture-v1.json"))
        parity = read_json(os.path.join(FIX, "classifier-parity-v1.json"))
        tol = parity["tolerance"]

        def dense(x, layer):
            return [sum(a * b for a, b in zip(row, x)) + bias
                    for row, bias in zip(layer["weights"], layer["bias"])]
        worst, n = 0.0, 0
        for case in parity["cases"]:
            f = ref.raw_features(case["input"])
            if case["expected"] is None:
                self.assertIsNone(f)
                continue
            x = [(f[i] - w["input_offset"][i]) * w["input_scale"][i] for i in range(16)]
            h1 = [math.tanh(v) for v in dense(x, w["dense1"])]
            h2 = [math.tanh(v) for v in dense(h1, w["dense2"])]
            z = dense(h2, w["dense3"])[0]
            y = 1.0 / (1.0 + math.exp(-z))
            worst = max(worst, abs(y - case["expected"]))
            n += 1
        self.assertGreaterEqual(n, 64)
        self.assertLessEqual(worst, tol)


# ---------------------------------------------------------------------------
class SplitBySession(unittest.TestCase):
    def test_no_session_on_both_sides_and_deterministic(self):
        rnd = random.Random(5)
        for n in range(2, 40):
            ids = ["session-%d-%d" % (n, rnd.randrange(10 ** 6)) for _ in range(n)]
            tr, he = ds.split_sessions(ids)
            self.assertEqual(set(tr) & set(he), set())
            self.assertEqual(set(tr) | set(he), set(ids))
            self.assertGreaterEqual(len(he), 1)
            self.assertGreaterEqual(len(tr), 1)
            self.assertEqual((tr, he), ds.split_sessions(list(reversed(ids))))

    def test_fewer_than_two_sessions_is_an_error(self):
        with self.assertRaises(ValueError):
            ds.split_sessions(["only"])

    def test_evaluate_uses_the_same_split(self):
        w = read_json(SYN_WEIGHTS)
        rows = []
        for s in range(6):
            for i in range(6):
                rows.append({"session_id": "s%d" % s, "source": "real", "label": i % 2,
                             "score": 0.5 + 0.01 * i, "raw": {
                                 "hz": 1000.0, "peakiness": 10.0 + i, "pNorm": 0.5, "rNorm": 0.5,
                                 "riseRatio": 1.5, "mNorm": 0.5, "penalty": 1.0, "hasOtherLane": False,
                                 "lrRatio": 0.0, "nearMags": [0.1] * 5 + [1.0] + [0.1] * 5}})
        rep = evaluate.evaluate(rows, w, SYN_WEIGHTS, "0" * 64)
        tr, he = ds.split_sessions([r["session_id"] for r in rows])
        self.assertEqual(rep["split"]["train_sessions"], tr)
        self.assertEqual(rep["split"]["heldout_sessions"], he)
        self.assertEqual(rep["heldout"]["rows"], 6 * len(he))


class AucAndOperatingPoint(unittest.TestCase):
    def test_hand_computed_cases(self):
        self.assertAlmostEqual(evaluate.roc_auc([0.1, 0.4, 0.35, 0.8], [0, 0, 1, 1]), 0.75)
        self.assertEqual(evaluate.roc_auc([0.1, 0.2, 0.8, 0.9], [0, 0, 1, 1]), 1.0)
        self.assertEqual(evaluate.roc_auc([0.9, 0.8, 0.2, 0.1], [0, 0, 1, 1]), 0.0)

    def test_ties_count_half(self):
        self.assertEqual(evaluate.roc_auc([0.5, 0.5], [0, 1]), 0.5)
        self.assertEqual(evaluate.roc_auc([0.3, 0.3, 0.3, 0.3], [0, 1, 0, 1]), 0.5)
        # pos {0.5, 0.9}, neg {0.5, 0.1}: pairs (0.5>0.5 tie, 0.5>0.1, 0.9>0.5, 0.9>0.1) = (0.5+1+1+1)/4
        self.assertAlmostEqual(evaluate.roc_auc([0.5, 0.9, 0.5, 0.1], [1, 1, 0, 0]), 0.875)

    def test_single_class_or_bad_scores_are_undefined_never_a_number(self):
        self.assertIsNone(evaluate.roc_auc([0.1, 0.9], [1, 1]))
        self.assertIsNone(evaluate.roc_auc([0.1, 0.9], [0, 0]))
        self.assertIsNone(evaluate.roc_auc([], []))
        self.assertIsNone(evaluate.roc_auc([0.1, float("nan")], [0, 1]))
        self.assertIsNone(evaluate.roc_auc([0.1, None], [0, 1]))

    def test_reject_at_retention(self):
        pos = [0.9, 0.8, 0.7, 0.6, 0.5]
        neg = [0.1, 0.65, 0.3]
        t, kept, rej = evaluate.reject_at_retention(pos + neg, [1] * 5 + [0] * 3, 0.8)
        self.assertEqual((t, kept), (0.6, 0.8))
        self.assertAlmostEqual(rej, 2.0 / 3.0)
        # 95 % of 20 positives is exactly 19 rows, not 20 by float error
        pos20 = [0.5 + 0.01 * i for i in range(20)]
        t, kept, _ = evaluate.reject_at_retention(pos20 + [0.0], [1] * 20 + [0], 0.95)
        self.assertGreaterEqual(kept, 0.95)
        self.assertEqual(t, pos20[1])
        self.assertIsNone(evaluate.reject_at_retention([0.1, 0.2], [1, 1], 0.95))

    def test_honest_threshold_is_picked_on_the_train_side(self):
        # train-side positives score 0.5..0.9 -> threshold (95 % of 5 = all 5) = 0.5.
        # Held-out positives 0.45 (lost) and 0.8; held-out negatives 0.2 (rejected) and 0.6.
        w = read_json(SYN_WEIGHTS)

        def row(session, label, value):
            return {"session_id": session, "source": "real", "label": label, "score": 0.5, "raw": value}
        rows = [row("a", 1, v) for v in (0.5, 0.6, 0.7, 0.8, 0.9)] + [row("a", 0, v) for v in (0.1, 0.2, 0.3)]
        held = [row("b", 1, 0.45), row("b", 1, 0.8), row("b", 0, 0.2), row("b", 0, 0.6)]
        orig_score, orig_split = evaluate.ref.score, evaluate.ds.split_sessions
        try:
            evaluate.ref.score = lambda weights, raw: raw      # the "model" returns the planted value
            evaluate.ds.split_sessions = lambda ids: (["a"], ["b"])
            rep = evaluate.evaluate(rows + held, w, SYN_WEIGHTS, "0" * 64)
        finally:
            evaluate.ref.score, evaluate.ds.split_sessions = orig_score, orig_split
        h = rep["heldout"]
        self.assertEqual(h["train_side_threshold"], 0.5)
        self.assertEqual(h["retention_label1"], 0.5)           # 0.8 kept, 0.45 lost
        self.assertEqual(h["reject_label0"], 0.5)              # 0.2 rejected, 0.6 not
        # the optimistic number picks its threshold on the held-out positives themselves
        self.assertEqual(h["insample_retention"], 1.0)
        self.assertEqual(h["insample_reject_label0"], 0.5)

    def test_ties_at_the_threshold_are_kept_and_not_rejected(self):
        t, kept, rej = evaluate.reject_at_retention([0.5, 0.6, 0.7, 0.8, 0.5, 0.4], [1, 1, 1, 1, 0, 0], 1.0)
        self.assertEqual((t, kept, rej), (0.5, 1.0, 0.5))      # a negative AT the threshold is not rejected
        t, kept, rej = evaluate.reject_at_retention([0.5, 0.5, 0.5, 0.2], [1, 1, 1, 0], 0.95)
        self.assertEqual((t, kept, rej), (0.5, 1.0, 1.0))      # all positives tied: all retained
        self.assertEqual(evaluate.rates_at_threshold([0.5, 0.5, 0.4, 0.5], [1, 1, 0, 0], 0.5), (1.0, 0.5))
        self.assertIsNone(evaluate.rates_at_threshold([0.5, 0.5], [1, 1], 0.5))

    def test_evaluate_reports_undefined_auc_for_a_one_label_heldout(self):
        w = read_json(SYN_WEIGHTS)
        rows = []
        for s in range(5):
            for i in range(4):
                rows.append({"session_id": "s%d" % s, "source": "real", "label": 1, "score": 0.7,
                             "raw": {"hz": 1000.0, "peakiness": 10.0, "pNorm": 0.5, "rNorm": 0.5,
                                     "riseRatio": 1.5, "mNorm": 0.5, "penalty": 1.0,
                                     "hasOtherLane": False, "lrRatio": 0.0,
                                     "nearMags": [0.1] * 5 + [1.0] + [0.1] * 5}})
        rep = evaluate.evaluate(rows, w, SYN_WEIGHTS, "0" * 64)
        self.assertIsNone(rep["heldout"]["auc_model"])
        self.assertIsNone(rep["heldout"]["insample_reject_label0"])
        self.assertIsNone(rep["heldout"]["retention_label1"])
        self.assertIsNone(rep["heldout"]["reject_label0"])
        json.dumps(rep, allow_nan=False)           # no NaN leaks into the report


# ---------------------------------------------------------------------------
class GateFailsClosed(TempDirCase):
    def setUp(self):
        super().setUp()
        self.weights = os.path.join(self.tmp, "w.json")
        write_json(self.weights, {"feature_set": 1, "model": "candidate-x"})
        self.report = {
            "rows_total": 400, "sessions_total": 8, "source_composition": {"real": 400},
            "dataset_sha256": "d" * 64, "weights_sha256": gate.sha256_file(self.weights),
            "heldout": {"rows": 100, "sessions": 2, "label1": 55, "label0": 45, "auc_model": 0.90,
                        "auc_model_ci95_low": 0.80,
                        "auc_baseline": 0.70, "retention_target": 0.95, "insample_retention": 0.96,
                        "insample_reject_label0": 0.5, "train_side_threshold": 0.4,
                        "retention_label1": 0.94, "reject_label0": 0.6}}
        self.manifest = {"dataset_sha256": "d" * 64, "sources": {"real": 400}, "rows": 400}
        self.meta = {"dataset_sha256": "d" * 64, "weights_sha256": self.report["weights_sha256"]}

    def fails(self, report=None, manifest="default", meta="default"):
        return gate.check(self.report if report is None else report, self.weights,
                          self.manifest if manifest == "default" else manifest,
                          self.meta if meta == "default" else meta)

    def assertFailsWith(self, fragment, report):
        f = self.fails(report)
        self.assertTrue(f, "gate passed but should have failed on: " + fragment)
        self.assertTrue(any(fragment in x for x in f), (fragment, f))

    def test_a_good_report_passes(self):
        self.assertEqual(self.fails(), [])

    def test_synthetic_source_never_passes(self):
        r = copy.deepcopy(self.report)
        r["source_composition"] = {"synthetic": 400}
        self.assertFailsWith("not all real", r)
        r["source_composition"] = {"real": 300, "synthetic": 100}
        self.assertFailsWith("not all real", r)
        r["source_composition"] = {"real": 400, "unknown": 1}
        self.assertFailsWith("not all real", r)

    def test_too_few_rows(self):
        r = copy.deepcopy(self.report)
        r["rows_total"] = 299
        r["source_composition"] = {"real": 299}
        self.assertFailsWith("only 299 labelled rows", r)

    def test_too_few_sessions(self):
        r = copy.deepcopy(self.report)
        r["sessions_total"] = 5
        self.assertFailsWith("only 5 sessions", r)
        r["sessions_total"] = 6
        self.assertEqual(self.fails(r), [])

    def test_heldout_too_small_or_single_label(self):
        r = copy.deepcopy(self.report)
        r["heldout"].update(rows=59, label1=30, label0=29)
        self.assertFailsWith("held-out has 59 rows", r)
        r = copy.deepcopy(self.report)
        r["heldout"].update(rows=100, label1=100, label0=0)
        self.assertFailsWith("label0", r)
        r["heldout"].update(label1=0, label0=100)
        self.assertFailsWith("label1", r)

    def test_auc_below_floor(self):
        r = copy.deepcopy(self.report)
        r["heldout"].update(auc_model=0.79, auc_baseline=0.5)
        self.assertFailsWith("< 0.80", r)

    def test_auc_not_above_baseline_plus_margin(self):
        r = copy.deepcopy(self.report)
        r["heldout"].update(auc_model=0.85, auc_baseline=0.82)
        self.assertFailsWith("baseline score AUC", r)
        r["heldout"].update(auc_model=0.88, auc_baseline=0.83, auc_model_ci95_low=0.85)   # exactly the margin: passes
        self.assertEqual(self.fails(r), [])

    def test_rejection_below_floor(self):
        r = copy.deepcopy(self.report)
        r["heldout"]["insample_reject_label0"] = 0.29
        self.assertFailsWith("label-0 rows rejected", r)

    def test_retention_below_target(self):
        r = copy.deepcopy(self.report)
        r["heldout"]["retention_target"] = 0.90
        self.assertFailsWith("retention", r)
        r = copy.deepcopy(self.report)
        r["heldout"]["insample_retention"] = 0.94
        self.assertFailsWith("in-sample retention", r)

    def test_weights_hash_mismatch(self):
        r = copy.deepcopy(self.report)
        r["weights_sha256"] = "0" * 64
        self.assertFailsWith("sha256 mismatch", r)
        with open(self.weights, "a", encoding="utf-8") as fh:        # weights edited after the report
            fh.write(" ")
        self.assertFailsWith("sha256 mismatch", self.report)

    def test_line_endings_do_not_change_the_weights_hash(self):
        with open(self.weights, "rb") as fh:
            lf = fh.read()
        crlf = os.path.join(self.tmp, "w-crlf.json")
        with open(crlf, "wb") as fh:
            fh.write(lf.replace(b"{", b"{" + bytes([13, 10]), 1))
        with open(self.weights, "wb") as fh:
            fh.write(lf.replace(b"{", b"{" + bytes([10]), 1))
        self.assertEqual(gate.sha256_file(crlf), gate.sha256_file(self.weights))

    def test_missing_weights_file(self):
        f = gate.check(self.report, os.path.join(self.tmp, "nope.json"))
        self.assertTrue(any("cannot read weights" in x for x in f))

    def test_dataset_hash_must_match_the_manifest(self):
        f = self.fails(manifest=dict(self.manifest, dataset_sha256="e" * 64))
        self.assertTrue(any("does not match the manifest" in x for x in f))
        f = self.fails(manifest=dict(self.manifest, sources={"real": 300, "synthetic": 100}))
        self.assertTrue(any("non-real" in x for x in f))
        f = self.fails(manifest=dict(self.manifest, rows=399))
        self.assertTrue(any("manifest rows" in x for x in f))

    def test_manifest_and_training_metadata_are_mandatory(self):
        self.assertTrue(any("manifest is mandatory" in x for x in self.fails(manifest=None)))
        self.assertTrue(any("training metadata is mandatory" in x for x in self.fails(meta=None)))
        self.assertTrue(any("manifest is mandatory" in x for x in self.fails(manifest="not a dict")))
        for key in ("dataset_sha256", "weights_sha256"):
            m = dict(self.meta)
            del m[key]
            self.assertTrue(self.fails(meta=m), key)

    def test_trained_on_one_dataset_evaluated_on_another_fails(self):
        f = self.fails(meta=dict(self.meta, dataset_sha256="e" * 64))
        self.assertTrue(any("trained on a different dataset" in x for x in f), f)

    def test_training_metadata_must_name_the_weights_file(self):
        f = self.fails(meta=dict(self.meta, weights_sha256="0" * 64))
        self.assertTrue(any("training metadata weights sha256" in x for x in f), f)

    def test_rates_and_aucs_outside_zero_one_fail_closed(self):
        for key, bad in (("auc_model", 1.5), ("auc_baseline", -5), ("auc_model", -0.1),
                         ("insample_retention", 1.01), ("insample_reject_label0", 2),
                         ("retention_label1", 1.2), ("reject_label0", -0.2),
                         ("retention_target", 7)):
            r = copy.deepcopy(self.report)
            r["heldout"][key] = bad
            f = self.fails(r)
            self.assertTrue(any("outside [0, 1]" in x for x in f), (key, bad, f))

    def test_counts_must_be_non_negative_integers(self):
        for path, bad in ((("rows_total",), -1), (("rows_total",), 400.5), (("sessions_total",), 5.0),
                          (("heldout", "rows"), -100), (("heldout", "label1"), 55.5)):
            r = copy.deepcopy(self.report)
            cur = r
            for k in path[:-1]:
                cur = cur[k]
            cur[path[-1]] = bad
            f = self.fails(r)
            self.assertTrue(any("non-negative integer" in x for x in f), (path, bad, f))

    def test_honest_threshold_conditions(self):
        r = copy.deepcopy(self.report)
        r["heldout"]["retention_label1"] = 0.89
        self.assertFailsWith("train-side threshold the held-out set keeps only", r)
        r["heldout"]["retention_label1"] = 0.90
        self.assertEqual(self.fails(r), [])
        r["heldout"]["reject_label0"] = 0.29
        self.assertFailsWith("train-side threshold the held-out set rejects only", r)
        r = copy.deepcopy(self.report)
        r["heldout"]["insample_reject_label0"] = 0.95      # a great optimistic number does not rescue it
        r["heldout"]["reject_label0"] = 0.1
        self.assertFailsWith("rejects only", r)

    def test_auc_exactly_on_the_margin_fails_closed_by_binary_rounding(self):
        self.assertGreater(0.78 + 0.05, 0.83)         # the float edge, not a bug in the gate
        r = copy.deepcopy(self.report)
        r["heldout"].update(auc_model=0.83, auc_baseline=0.78, auc_model_ci95_low=0.8)
        self.assertFailsWith("baseline score AUC", r)

    def test_removing_any_single_field_fails(self):
        def leaves(d, path=()):
            for k, v in d.items():
                if isinstance(v, dict):
                    yield from leaves(v, path + (k,))
                else:
                    yield path + (k,)
        for path in list(leaves(self.report)):
            r = copy.deepcopy(self.report)
            cur = r
            for k in path[:-1]:
                cur = cur[k]
            del cur[path[-1]]
            self.assertTrue(self.fails(r), "gate passed without " + ".".join(path))

    def test_nan_inf_bool_and_string_metrics_fail(self):
        for bad in (float("nan"), float("inf"), -float("inf"), True, "0.9", None):
            for key in ("auc_model", "auc_baseline", "insample_reject_label0",
                        "insample_retention", "rows", "label1", "label0"):
                r = copy.deepcopy(self.report)
                r["heldout"][key] = bad
                self.assertTrue(self.fails(r), "passed with %s=%r" % (key, bad))

    def test_report_that_is_not_an_object_or_unreadable_fails(self):
        self.assertTrue(gate.check([], self.weights))
        self.assertTrue(gate.check(None, self.weights))
        self.assertTrue(gate.check_files(os.path.join(self.tmp, "missing.json"), self.weights))
        p = os.path.join(self.tmp, "bad.json")
        with open(p, "w", encoding="utf-8") as fh:
            fh.write("{not json")
        self.assertTrue(gate.check_files(p, self.weights))
        # a good report with an unreadable manifest / metadata still fails
        rp = os.path.join(self.tmp, "good.json")
        write_json(rp, self.report)
        self.assertTrue(gate.check_files(rp, self.weights, p, None))

    def test_nan_token_in_a_report_file_fails(self):
        p = os.path.join(self.tmp, "rep.json")
        with open(p, "w", encoding="utf-8") as fh:
            fh.write(json.dumps(self.report).replace("0.9,", "NaN,", 1))
        self.assertTrue(gate.check_files(p, self.weights))

    def test_cli_exit_codes(self):
        rp = os.path.join(self.tmp, "r.json")
        mp = os.path.join(self.tmp, "m.json")
        tp = os.path.join(self.tmp, "t.json")
        write_json(rp, self.report)
        write_json(mp, self.manifest)
        write_json(tp, self.meta)
        args = ["--report", rp, "--weights", self.weights, "--manifest", mp, "--meta", tp]
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(gate.main(args), 0)
        bad = copy.deepcopy(self.report)
        bad["source_composition"] = {"synthetic": 400}
        write_json(rp, bad)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(gate.main(args), 1)


class CommittedSyntheticBootstrap(TempDirCase):
    """The committed synthetic model + report: pipeline artefacts, and the proof
    that a synthetic model cannot pass."""

    def test_report_belongs_to_the_weights_and_the_dataset_rebuilds(self):
        report = read_json(SYN_REPORT)
        self.assertEqual(report["weights_sha256"], gate.sha256_file(SYN_WEIGHTS))
        self.assertEqual(report["source_composition"], {"synthetic": report["rows_total"]})
        logs = sorted(os.path.join(SYN_LOGS, n) for n in os.listdir(SYN_LOGS) if n.endswith(".jsonl"))
        self.assertGreaterEqual(len(logs), 6)
        m = ds.build_dataset(logs, self.tmp)
        self.assertEqual(m["dataset_sha256"], report["dataset_sha256"])
        self.assertEqual(m["dataset_sha256"], read_json(SYN_MANIFEST)["dataset_sha256"])
        self.assertEqual(m["dataset_sha256"], read_json(SYN_META)["dataset_sha256"])
        self.assertEqual(read_json(SYN_META)["weights_sha256"], gate.sha256_file(SYN_WEIGHTS))
        self.assertGreaterEqual(m["rows"], 300)
        self.assertGreater(m["label1"], 50)
        self.assertGreater(m["label0"], 50)
        self.assertEqual(m["sources"], {"synthetic": m["rows"]})

    def test_the_gate_rejects_it_for_being_synthetic(self):
        fails = gate.check_files(SYN_REPORT, SYN_WEIGHTS, SYN_MANIFEST, SYN_META)
        self.assertTrue(any("not all real" in f for f in fails), fails)
        # even with the evidence "fixed up" so it looks real, the manifest still says synthetic
        rep = read_json(SYN_REPORT)
        rep["source_composition"] = {"real": rep["rows_total"]}
        f = gate.check(rep, SYN_WEIGHTS, read_json(SYN_MANIFEST), read_json(SYN_META))
        self.assertTrue(any("non-real" in x for x in f), f)

    def test_synthetic_logs_say_so_in_session_start(self):
        for n in os.listdir(SYN_LOGS):
            with open(os.path.join(SYN_LOGS, n), "r", encoding="utf-8") as fh:
                head = json.loads(fh.readline())
            self.assertEqual(head["ev"], "session_start")
            self.assertEqual(head["source"], "synthetic")
            self.assertEqual(head["log_schema"], 3)

    def test_total_size_of_committed_logs_stays_small(self):
        total = sum(os.path.getsize(os.path.join(SYN_LOGS, n)) for n in os.listdir(SYN_LOGS))
        self.assertLess(total, 1_000_000)


class ExportedWeights(unittest.TestCase):
    """What the exporter writes must be what CandidateClassifier::parseWeights accepts."""

    def check_like_the_cpp_parser(self, w):
        self.assertEqual(w["feature_set"], 1)
        shapes = {"dense1": (16, 16), "dense2": (8, 16), "dense3": (1, 8)}
        for k, (o, i) in shapes.items():
            self.assertEqual(len(w[k]["weights"]), o)
            self.assertTrue(all(len(r) == i for r in w[k]["weights"]))
            self.assertEqual(len(w[k]["bias"]), o)
            for v in [x for r in w[k]["weights"] for x in r] + w[k]["bias"]:
                self.assertTrue(math.isfinite(v) and abs(v) <= 1000.0)
        self.assertEqual(len(w["input_offset"]), 16)
        self.assertEqual(len(w["input_scale"]), 16)
        for o, s in zip(w["input_offset"], w["input_scale"]):
            self.assertTrue(math.isfinite(o) and abs(o) <= 1e6)
            self.assertTrue(math.isfinite(s) and 1e-6 <= abs(s) <= 1e6)

    def test_committed_model_respects_the_cpp_limits_and_the_reference_loader_reads_it(self):
        w = ref.load_weights(SYN_WEIGHTS)
        self.check_like_the_cpp_parser(w)
        self.assertEqual(w["model"], "synthetic-bootstrap-v0")
        self.assertFalse(w["model"].startswith("untrained-"))

    def test_committed_parity_file_matches_the_reference(self):
        w = ref.load_weights(SYN_WEIGHTS)
        p = read_json(os.path.join(SYN_DIR, "synthetic-bootstrap-v0.parity.json"))
        self.assertGreaterEqual(len(p["cases"]), 8)
        for c in p["cases"]:
            self.assertAlmostEqual(ref.score(w, c["input"]), c["expected"], delta=1e-12)


# ---------------------------------------------------------------------------
class EmbeddedModelGate(TempDirCase):
    def test_the_models_the_app_embeds_today_pass(self):
        self.assertEqual(check_embedded_models.check_models_dir(os.path.join(ROOT, "models")), [])

    def test_untrained_placeholder_is_allowed_without_a_report(self):
        shutil.copy(os.path.join(ROOT, "models", "candidate-classifier-untrained-v1.json"), self.tmp)
        self.assertEqual(check_embedded_models.check_models_dir(self.tmp), [])

    def test_a_trained_model_without_a_report_fails(self):
        shutil.copy(SYN_WEIGHTS, self.tmp)
        problems = check_embedded_models.check_models_dir(self.tmp)
        self.assertEqual(len(problems), 1)
        self.assertIn("lacks synthetic-bootstrap-v0.eval-report.json", problems[0])

    def test_the_synthetic_report_does_not_get_it_through(self):
        for f in (SYN_WEIGHTS, SYN_REPORT, SYN_MANIFEST, SYN_META):
            shutil.copy(f, self.tmp)
        problems = check_embedded_models.check_models_dir(self.tmp)
        self.assertTrue(problems)
        self.assertTrue(any("not all real" in p for p in problems), problems)

    def test_a_good_looking_report_for_other_weights_does_not_get_it_through(self):
        # a report that would pass the gate, but belongs to a different weights file
        w = os.path.join(self.tmp, "candidate-real-v1.json")
        doc = read_json(SYN_WEIGHTS)
        doc["model"] = "candidate-real-v1"
        write_json(w, doc)
        rep = {"rows_total": 400, "sessions_total": 8, "source_composition": {"real": 400},
               "weights_sha256": "a" * 64, "dataset_sha256": "d" * 64,
               "heldout": {"rows": 100, "sessions": 2, "label1": 55, "label0": 45, "auc_model": 0.9,
                           "auc_model_ci95_low": 0.8,
                           "auc_baseline": 0.7, "retention_target": 0.95,
                           "insample_retention": 0.96, "insample_reject_label0": 0.5,
                           "train_side_threshold": 0.4, "retention_label1": 0.94, "reject_label0": 0.6}}
        man = {"dataset_sha256": "d" * 64, "sources": {"real": 400}, "rows": 400}
        meta = {"dataset_sha256": "d" * 64, "weights_sha256": gate.sha256_file(w)}
        rp = os.path.join(self.tmp, "candidate-real-v1.eval-report.json")
        write_json(rp, rep)
        write_json(os.path.join(self.tmp, "candidate-real-v1.manifest.json"), man)
        mp = os.path.join(self.tmp, "candidate-real-v1.meta.json")
        write_json(mp, meta)
        problems = check_embedded_models.check_models_dir(self.tmp)
        self.assertTrue(any("sha256 mismatch" in p for p in problems), problems)
        rep["weights_sha256"] = gate.sha256_file(w)          # now it belongs: and passes
        write_json(rp, rep)
        self.assertEqual(check_embedded_models.check_models_dir(self.tmp), [])
        meta["dataset_sha256"] = "e" * 64                    # trained on another dataset
        write_json(mp, meta)
        self.assertTrue(any("different dataset" in p for p in check_embedded_models.check_models_dir(self.tmp)))

    def test_untrained_name_does_not_launder_trained_weights(self):
        doc = read_json(SYN_WEIGHTS)
        doc["model"] = "untrained-evil"
        write_json(os.path.join(self.tmp, "evil.json"), doc)
        problems = check_embedded_models.check_models_dir(self.tmp)
        self.assertTrue(any("not a known placeholder" in p for p in problems), problems)

    def test_the_known_placeholder_id_with_other_weights_fails(self):
        doc = read_json(SYN_WEIGHTS)
        doc["model"] = "untrained-fixture-v1"
        write_json(os.path.join(self.tmp, "fake.json"), doc)
        problems = check_embedded_models.check_models_dir(self.tmp)
        self.assertTrue(any("different weights than the pinned" in p for p in problems), problems)

    def test_the_pinned_placeholder_passes_with_crlf_line_endings(self):
        src = os.path.join(ROOT, "models", "candidate-classifier-untrained-v1.json")
        with open(src, "rb") as fh:
            data = fh.read().replace(bytes([13, 10]), bytes([10]))
        with open(os.path.join(self.tmp, "p.json"), "wb") as fh:
            fh.write(data.replace(bytes([10]), bytes([13, 10])))
        self.assertEqual(check_embedded_models.check_models_dir(self.tmp), [])

    def test_empty_or_missing_directory_fails(self):
        self.assertTrue(check_embedded_models.check_models_dir(self.tmp))
        self.assertTrue(check_embedded_models.check_models_dir(os.path.join(self.tmp, "nope")))


# ---------------------------------------------------------------------------
def toy_rows(n_sessions=8, per_session=30, seed=3):
    rnd = random.Random(seed)
    rows = []
    for s in range(n_sessions):
        for i in range(per_session):
            label = i % 2
            pk = rnd.uniform(25.0, 60.0) if label else rnd.uniform(10.0, 16.0)
            centre = 10.0 ** rnd.uniform(-2.0, 0.0)
            skirt = centre * (0.02 if label else 0.4)
            raw = {"hz": 2.0 ** rnd.uniform(7.0, 13.0), "peakiness": pk,
                   "pNorm": rnd.uniform(0.6, 1.0) if label else rnd.uniform(0.1, 0.5),
                   "rNorm": rnd.random(), "riseRatio": 2.0 ** rnd.uniform(-1, 3), "mNorm": rnd.random(),
                   "penalty": 1.0, "hasOtherLane": False, "lrRatio": 0.0,
                   "nearMags": [skirt] * 3 + [skirt, skirt, centre, skirt, skirt] + [skirt] * 3}
            rows.append({"session_id": "toy-%d" % s, "source": "real", "label": label,
                         "raw": raw, "features": ref.raw_features(raw), "score": rnd.random()})
    return rows


@unittest.skipUnless(HAVE_NUMPY, "numpy not installed: training tests skipped")
class TrainingWithNumpy(TempDirCase):
    def test_separable_toy_data_reaches_high_auc_and_exports_valid_weights(self):
        import train_mlp
        rows = toy_rows()
        doc, meta = train_mlp.train(rows, "toy-v1", max_epochs=300)
        train_mlp.validate_document(doc)
        ExportedWeights().check_like_the_cpp_parser(doc)
        sessions = {r["session_id"] for r in rows}
        _, held = ds.split_sessions(sessions)
        heldrows = [r for r in rows if r["session_id"] in held]
        scores = [ref.score(doc, r["raw"]) for r in heldrows]
        auc = evaluate.roc_auc(scores, [r["label"] for r in heldrows])
        self.assertGreater(auc, 0.95, auc)
        self.assertEqual(set(meta["split"]["heldout_sessions_untouched"]), set(held))
        self.assertFalse(set(meta["split"]["fit_sessions"]) & set(held))
        self.assertFalse(set(meta["split"]["validation_sessions"]) & set(held))
        self.assertFalse(set(meta["split"]["fit_sessions"]) & set(meta["split"]["validation_sessions"]))

    def test_same_seed_is_bit_identical_and_a_different_seed_is_not(self):
        import train_mlp
        rows = toy_rows()
        a, _ = train_mlp.train(rows, "toy-v1", seed=11, max_epochs=60)
        b, _ = train_mlp.train(rows, "toy-v1", seed=11, max_epochs=60)
        c, _ = train_mlp.train(rows, "toy-v1", seed=12, max_epochs=60)
        self.assertEqual(json.dumps(a, sort_keys=True), json.dumps(b, sort_keys=True))
        self.assertNotEqual(json.dumps(a, sort_keys=True), json.dumps(c, sort_keys=True))

    def test_the_exporter_refuses_what_the_app_would_reject(self):
        import numpy as np
        import train_mlp
        p = train_mlp.init_params(np.random.default_rng(1))
        off, sc = np.zeros(16), np.ones(16)
        p["w1"][0, 0] = float("nan")
        with self.assertRaises(ValueError):
            train_mlp.export_weights(p, off, sc, "x")
        p = train_mlp.init_params(np.random.default_rng(1))
        bad = sc.copy()
        bad[3] = 0.0                                   # a dead input
        with self.assertRaises(ValueError):
            train_mlp.export_weights(p, off, bad, "x")
        bad[3] = 2.0e6
        with self.assertRaises(ValueError):
            train_mlp.export_weights(p, off, bad, "x")
        p["w2"][1, 1] = 5000.0                         # clipped, counted, still valid
        doc, clipped = train_mlp.export_weights(p, off, sc, "x")
        self.assertEqual(clipped, 1)
        train_mlp.validate_document(doc)

    def test_constant_feature_gets_a_scale_the_app_accepts(self):
        import numpy as np
        import train_mlp
        x = np.zeros((10, 16))
        x[:, 1] = np.arange(10)
        off, sc = train_mlp.standardise(x)
        self.assertTrue(np.all(np.abs(sc) >= 1e-6))
        self.assertEqual(sc[0], 1.0)                   # constant column: neutral scale

    def test_one_label_on_a_side_is_an_error_not_a_silent_model(self):
        import train_mlp
        rows = toy_rows()
        for r in rows:
            r["label"] = 1
        with self.assertRaises(ValueError):
            train_mlp.train(rows, "toy-v1", max_epochs=5)

    def test_the_reserved_placeholder_name_is_refused(self):
        import train_mlp
        p = os.path.join(self.tmp, "d.jsonl")
        with open(p, "w", encoding="utf-8", newline="\n") as fh:
            for r in toy_rows():
                fh.write(json.dumps(r) + "\n")
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(train_mlp.main(["--dataset", p, "--name", "untrained-x",
                                             "--out", os.path.join(self.tmp, "w.json")]), 2)


# ---------------------------------------------------------------------------
# Fix pass after the whole-phase review (M1-M6)
def read_events(path):
    return ds.load_events(path)[0]


def with_header(events, **changes):
    """Copy of `events` whose session_start gets `changes`; a None value deletes the key."""
    out = copy.deepcopy(events)
    for e in out:
        if e.get("ev") == "session_start":
            for k, v in changes.items():
                if v is None:
                    e.pop(k, None)
                else:
                    e[k] = v
            break
    return out


class M1ProvenanceIsFailClosed(TempDirCase):
    def real_events(self):
        return read_events(os.path.join(FIX, "session-nn-dataset.jsonl"))

    def test_the_committed_synthetic_set_with_source_stripped_is_not_real(self):
        for n in sorted(os.listdir(SYN_LOGS)):
            events = with_header(read_events(os.path.join(SYN_LOGS, n)), source=None)
            self.assertNotEqual(ds.classify_provenance(events), "real", n)
            self.assertEqual(ds.classify_provenance(events), "synthetic", n)

    def test_stripping_every_marker_but_keeping_no_evidence_is_unknown(self):
        events = with_header(read_events(os.path.join(SYN_LOGS, sorted(os.listdir(SYN_LOGS))[0])),
                             source=None, generator=None, app_version=None, device=None, os=None)
        self.assertEqual(ds.classify_provenance(events), "unknown")

    def test_each_missing_piece_of_evidence_is_unknown(self):
        base = self.real_events()
        self.assertEqual(ds.classify_provenance(base), "real")
        for change in ({"app_version": None}, {"app_version": "dev"}, {"app_version": "1.5"},
                       {"app_version": "1.5.1-alpha"}, {"app_version": 151}, {"log_schema": None},
                       {"log_schema": 1}, {"log_schema": "3"}, {"log_schema": True},
                       {"source": "real"}, {"source": "reel"}):
            self.assertEqual(ds.classify_provenance(with_header(base, **change)), "unknown", change)

    def test_every_synthetic_marker_alone_is_enough(self):
        base = self.real_events()
        for change in ({"source": "synthetic"}, {"generator": "x"}, {"app_version": "synthetic"},
                       {"device": "Synthetic Interface"}, {"os": "synthetic"}):
            self.assertEqual(ds.classify_provenance(with_header(base, **change)), "synthetic", change)

    def test_source_app_is_allowed_and_two_headers_are_not(self):
        base = self.real_events()
        self.assertEqual(ds.classify_provenance(with_header(base, source="app")), "real")
        self.assertEqual(ds.classify_provenance(base[:1] + base), "unknown")

    def test_the_stripped_synthetic_set_is_still_not_real_through_the_builder(self):
        out = []
        for n in sorted(os.listdir(SYN_LOGS)):
            events = with_header(read_events(os.path.join(SYN_LOGS, n)), source=None)
            p = os.path.join(self.tmp, n)
            with open(p, "w", encoding="utf-8", newline="\n") as fh:
                for e in events:
                    fh.write(json.dumps(e) + "\n")
            out.append(p)
        m = ds.build_dataset(out, os.path.join(self.tmp, "o"))
        self.assertEqual(set(m["sources"]), {"synthetic"})


class M2SessionIdentityIsContent(TempDirCase):
    def copies(self, n, names=("a.jsonl", "a (1).jsonl", "b-renamed.jsonl")):
        src = os.path.join(FIX, "session-nn-dataset.jsonl")
        paths = []
        for name in names[:n]:
            p = os.path.join(self.tmp, name)
            shutil.copy(src, p)
            paths.append(p)
        return paths

    def test_three_copies_of_one_log_are_one_session(self):
        m = ds.build_dataset(self.copies(3), os.path.join(self.tmp, "o"))
        self.assertEqual(len(m["sessions"]), 1)
        self.assertEqual(m["duplicate_sessions"], {"identical_content": 2})
        self.assertEqual(m["rows"], 3)

    def test_line_endings_and_trailing_blank_lines_do_not_make_a_new_session(self):
        a, b = self.copies(2)
        with open(a, "rb") as fh:
            data = fh.read()
        with open(b, "wb") as fh:
            fh.write(data.replace(bytes([10]), bytes([13, 10])) + bytes([13, 10, 13, 10]))
        m = ds.build_dataset([a, b], os.path.join(self.tmp, "o"))
        self.assertEqual((len(m["sessions"]), m["duplicate_sessions"]), (1, {"identical_content": 1}))

    def test_renaming_a_file_keeps_its_session_id(self):
        ids = []
        for name in ("one.jsonl", "completely-different-name.jsonl"):
            p = os.path.join(self.tmp, name)
            shutil.copy(os.path.join(FIX, "session-nn-dataset.jsonl"), p)
            ids.append(ds.content_session_id(p))
        self.assertEqual(ids[0], ids[1])
        self.assertTrue(ids[0].startswith("s") and len(ids[0]) == 17)

    def test_different_content_is_a_different_session(self):
        a = os.path.join(FIX, "session-nn-dataset.jsonl")
        b = os.path.join(FIX, "session-nn-linked.jsonl")
        self.assertNotEqual(ds.content_session_id(a), ds.content_session_id(b))

    def test_a_copy_never_lands_on_both_sides_of_the_split(self):
        paths = []
        for i in range(6):
            p = os.path.join(self.tmp, "orig-%d.jsonl" % i)
            with open(p, "w", encoding="utf-8", newline="\n") as fh:
                fh.write(json.dumps(dict(REAL_HEADER, device="dev-%d" % i)) + "\n")
                fh.write(json.dumps({"ev": "note", "t": i}) + "\n")
            paths.append(p)
            q = os.path.join(self.tmp, "orig-%d (1).jsonl" % i)
            shutil.copy(p, q)
            paths.append(q)
        m = ds.build_dataset(paths, os.path.join(self.tmp, "o"))
        self.assertEqual(len(m["sessions"]), 6)
        self.assertEqual(m["duplicate_sessions"], {"identical_content": 6})
        tr, he = ds.split_sessions([s["session_id"] for s in m["sessions"]])
        self.assertFalse(set(tr) & set(he))


class M5LinkedStereoPlacementIsOneRow(TempDirCase):
    PATH = os.path.join(FIX, "session-nn-linked.jsonl")

    def build(self):
        m = ds.build_dataset([self.PATH], self.tmp)
        return m, ds.read_rows(os.path.join(self.tmp, "dataset.jsonl"))

    def test_one_row_per_placement_not_per_lane(self):
        m, rows = self.build()
        self.assertEqual(sorted((round(r["raw"]["hz"], 1), r["label"]) for r in rows),
                         [(1007.8, 1), (1500.0, 1), (2437.5, 0)])
        self.assertEqual(m["sessions"][0]["notch_sets"], 9)
        self.assertEqual(m["sessions"][0]["placements"], 5)

    def test_lanes_with_conflicting_verdicts_drop_the_placement(self):
        m, rows = self.build()
        self.assertEqual(m["dropped"].get("conflicting_verdicts"), 1)
        self.assertNotIn(500.0, [round(r["raw"]["hz"], 1) for r in rows])

    def test_a_single_verdict_on_either_lane_is_used_and_none_is_no_verdict(self):
        m, rows = self.build()
        # placement 2: only lane 1 was judged (FALSE) -> label 0 ; placement 4: nobody judged
        self.assertIn((2437.5, 0), [(round(r["raw"]["hz"], 1), r["label"]) for r in rows])
        self.assertEqual(m["dropped"], {"conflicting_verdicts": 1, "no_verdict": 1})

    def test_both_lanes_agreeing_gives_one_row_with_that_label(self):
        _, rows = self.build()
        self.assertEqual([r["label"] for r in rows if round(r["raw"]["hz"], 1) == 1007.8], [1])

    def test_the_row_carries_the_stereo_feature(self):
        _, rows = self.build()
        r = [r for r in rows if round(r["raw"]["hz"], 1) == 1007.8][0]
        self.assertTrue(r["raw"]["hasOtherLane"])

    def test_two_notches_on_the_same_lane_are_never_merged(self):
        events = read_events(self.PATH)
        first = [e for e in events if e["ev"] == "notch_set" and e["index"] == 0 and e["lane"] == 0][0]
        twice = copy.deepcopy(first)
        twice["t"] = 1500.0           # the same lane placing the same thing twice
        self.assertEqual(len(ds._placements([first, twice], [{}, {}])), 2)


class M6StatisticalFloor(TempDirCase):
    def test_hanley_mcneil_standard_error_hand_computed(self):
        # A = 0.8, n1 = n0 = 10: Q1 = A/(2-A), Q2 = 2A^2/(1+A)
        q1, q2 = 0.8 / 1.2, 2 * 0.64 / 1.8
        expect = math.sqrt((0.8 * 0.2 + 9 * (q1 - 0.64) + 9 * (q2 - 0.64)) / 100.0)
        self.assertAlmostEqual(evaluate.hanley_mcneil_se(0.8, 10, 10), expect, places=12)
        self.assertAlmostEqual(expect, 0.1, delta=0.012)     # the ~0.09-0.10 the floor addresses
        self.assertIsNone(evaluate.hanley_mcneil_se(None, 10, 10))
        self.assertIsNone(evaluate.hanley_mcneil_se(0.8, 1, 10))
        self.assertLess(evaluate.hanley_mcneil_se(0.8, 100, 100), evaluate.hanley_mcneil_se(0.8, 10, 10))

    def test_the_report_carries_se_interval_and_heldout_sessions(self):
        w = read_json(SYN_WEIGHTS)
        rows = []
        for s in range(8):
            for i in range(8):
                rows.append({"session_id": "s%d" % s, "source": "real", "label": i % 2,
                             "score": 0.3 + 0.07 * i, "raw": {
                                 "hz": 1000.0, "peakiness": 10.0 + 2 * i, "pNorm": 0.5, "rNorm": 0.5,
                                 "riseRatio": 1.5, "mNorm": 0.5, "penalty": 1.0, "hasOtherLane": False,
                                 "lrRatio": 0.0, "nearMags": [0.1] * 5 + [1.0] + [0.1] * 5}})
        h = evaluate.evaluate(rows, w, SYN_WEIGHTS, "0" * 64)["heldout"]
        self.assertEqual(h["sessions"], 2)
        auc, se = h["auc_model"], h["auc_model_se"]
        self.assertIsNotNone(se)
        self.assertAlmostEqual(h["auc_model_ci95_low"], max(0.0, auc - 1.96 * se), places=12)
        self.assertAlmostEqual(h["auc_model_ci95_high"], min(1.0, auc + 1.96 * se), places=12)
        json.dumps(h, allow_nan=False)

    def test_undefined_auc_gives_undefined_interval(self):
        side = evaluate._side([{"label": 1, "session_id": "a"}], [0.5], [0.5], 0.95)
        self.assertIsNone(side["auc_model_se"])
        self.assertIsNone(side["auc_model_ci95_low"])

    def gate_case(self):
        case = GateFailsClosed("test_a_good_report_passes")
        case.setUp()
        self.addCleanup(case.tearDown)
        return case

    def test_the_new_floors_are_in_the_single_thresholds_dict(self):
        t = gate.THRESHOLDS
        self.assertGreaterEqual(t["min_heldout_per_label"], 30)
        self.assertGreaterEqual(t["min_heldout_sessions"], 2)
        self.assertGreaterEqual(t["min_sessions"], 6)
        self.assertEqual(t["ci_lower_over_baseline"], 0.0)
        for k in ("min_rows", "min_heldout_rows", "min_auc", "auc_margin_over_baseline", "retention",
                  "min_reject_label0", "min_heldout_retention_at_train_threshold",
                  "min_heldout_reject_at_train_threshold"):
            self.assertIn(k, t)

    def test_heldout_rows_per_label_below_30_fail(self):
        case = self.gate_case()
        r = copy.deepcopy(case.report)
        r["heldout"].update(rows=70, label1=41, label0=29)
        case.assertFailsWith("held-out has 29 rows with label0", r)
        r["heldout"].update(rows=60, label1=30, label0=30)
        self.assertEqual(case.fails(r), [])

    def test_fewer_than_two_heldout_sessions_fail(self):
        case = self.gate_case()
        r = copy.deepcopy(case.report)
        r["heldout"]["sessions"] = 1
        case.assertFailsWith("held-out covers only 1 session", r)

    def test_fewer_than_six_sessions_fail(self):
        case = self.gate_case()
        r = copy.deepcopy(case.report)
        r["sessions_total"] = 5
        case.assertFailsWith("only 5 sessions (need >= 6)", r)

    def test_interval_lower_bound_must_reach_the_baseline(self):
        case = self.gate_case()
        r = copy.deepcopy(case.report)
        # the point estimate clears 0.80 and baseline + 0.05, but the interval reaches below the baseline
        r["heldout"].update(auc_model=0.84, auc_baseline=0.75, auc_model_ci95_low=0.74)
        case.assertFailsWith("lower end of the model's 95% AUC interval", r)
        r["heldout"]["auc_model_ci95_low"] = 0.75
        self.assertEqual(case.fails(r), [])

    def test_missing_interval_or_session_count_fails_closed(self):
        case = self.gate_case()
        for key in ("auc_model_ci95_low", "sessions"):
            r = copy.deepcopy(case.report)
            del r["heldout"][key]
            case.assertFailsWith("missing field heldout." + key, r)


class M3M4CMakeWiring(TempDirCase):
    """The registration is checked in the CMake text: no C++ build is needed."""

    def cmake(self, *rel):
        with open(os.path.join(ROOT, *rel), "r", encoding="utf-8") as fh:
            return fh.read()

    def test_without_python_the_embedded_model_gate_fails_instead_of_skipping(self):
        text = self.cmake("tests", "CMakeLists.txt")
        else_part = text[text.index("else()", text.index("nn_embedded_model_gate")):]
        m = re.search(r'add_test\(NAME nn_embedded_model_gate\s+COMMAND (.*?)\)\s*'
                      r'set_tests_properties\(nn_embedded_model_gate PROPERTIES (\w+) "([^"]+)"\)', else_part)
        self.assertIsNotNone(m, "the else-branch must register nn_embedded_model_gate with a property")
        self.assertEqual(m.group(2), "FAIL_REGULAR_EXPRESSION")
        self.assertIn("python3 not found", m.group(1))
        self.assertIn(m.group(3), m.group(1))          # the printed message matches the failing pattern
        # the other Python tests keep their skip behaviour
        self.assertIn("set_tests_properties(nn_pipeline PROPERTIES SKIP_REGULAR_EXPRESSION", else_part)

    def embedded_list(self):
        text = self.cmake("CMakeLists.txt")
        m = re.search(r"set\(HANDSFREE_EMBEDDED_MODELS\s+([^)]*)\)", text)
        self.assertIsNotNone(m, "root CMakeLists.txt must define HANDSFREE_EMBEDDED_MODELS")
        return text, [x.replace("${CMAKE_SOURCE_DIR}", ROOT) for x in m.group(1).split()]

    def test_one_list_feeds_the_binary_data_target_and_the_gate(self):
        text, files = self.embedded_list()
        self.assertTrue(files)
        block = text[text.index("juce_add_binary_data(HandsFreeModels"):]
        block = block[:block.index("\n)")]
        self.assertIn("SOURCES ${HANDSFREE_EMBEDDED_MODELS}", block)
        self.assertNotIn(".json", block)       # no second, hand-written path beside the list
        t = self.cmake("tests", "CMakeLists.txt")
        self.assertIn("HANDSFREE_EMBEDDED_MODELS", t)
        self.assertIn("--model-file", t)

    def test_the_real_list_passes_and_covers_the_models_folder(self):
        _, files = self.embedded_list()
        self.assertEqual(check_embedded_models.check_models_dir(os.path.join(ROOT, "models"), files), [])

    def test_a_json_in_models_that_cmake_does_not_embed_fails(self):
        _, files = self.embedded_list()
        d = os.path.join(self.tmp, "models")
        os.makedirs(d)
        shutil.copy(files[0], d)
        shutil.copy(SYN_WEIGHTS, d)
        problems = check_embedded_models.check_models_dir(d, [os.path.join(d, os.path.basename(files[0]))])
        self.assertTrue(any("synthetic-bootstrap-v0.json" in p and "not in the list" in p for p in problems),
                        problems)

    def test_a_listed_file_from_elsewhere_is_checked_not_ignored(self):
        _, files = self.embedded_list()
        elsewhere = os.path.join(self.tmp, "tools-nn-models")
        os.makedirs(elsewhere)
        for f in (SYN_WEIGHTS, SYN_REPORT, SYN_MANIFEST, SYN_META):
            shutil.copy(f, elsewhere)
        listed = files + [os.path.join(elsewhere, "synthetic-bootstrap-v0.json")]
        problems = check_embedded_models.check_models_dir(os.path.join(ROOT, "models"), listed)
        self.assertTrue(any("not all real" in p for p in problems), problems)

    def test_a_listed_file_that_does_not_exist_fails(self):
        problems = check_embedded_models.check_models_dir(os.path.join(ROOT, "models"),
                                                          [os.path.join(self.tmp, "ghost.json")])
        self.assertTrue(any("does not exist" in p for p in problems), problems)

    def test_cli_accepts_model_file_arguments(self):
        _, files = self.embedded_list()
        args = ["--models-dir", os.path.join(ROOT, "models")]
        for f in files:
            args += ["--model-file", f]
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(check_embedded_models.main(args), 0)
        self.assertIn("OK", out.getvalue())
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(check_embedded_models.main(args + ["--model-file", SYN_WEIGHTS]), 1)


# ---------------------------------------------------------------------------
# Lane C2: the assist authority (decision D5) and network-boosted rows (D8)
import export_assist  # noqa: E402


def separating_weights(model="candidate-real-v1"):
    """A hand-built MLP in the app's shape whose score depends only on log10(peakiness):
    ~0.99 for peakiness 100, ~0.01 for peakiness 2. No numpy, no training."""
    z16 = [0.0] * 16
    w1 = [list(z16) for _ in range(16)]
    w1[0][1] = 1.0
    w2 = [[0.0] * 16 for _ in range(8)]
    w2[0][0] = 1.0
    off = list(z16)
    off[1] = 1.0
    return {"feature_set": 1, "model": model, "input_offset": off, "input_scale": [1.0] * 16,
            "dense1": {"weights": w1, "bias": [0.0] * 16},
            "dense2": {"weights": w2, "bias": [0.0] * 8},
            "dense3": {"weights": [[8.0] + [0.0] * 7], "bias": [0.0]}}


def separable_rows(sessions=16, per_label=20, bad_label0_high=0, bad_label1_low=0):
    """Real-source rows. label 1 -> peakiness 100, label 0 -> peakiness 2, except the
    first `bad_label0_high` label-0 rows of EVERY session (peakiness 100: a false howl the
    network is sure about) and `bad_label1_low` label-1 rows (peakiness 2)."""
    rnd = random.Random(5)
    rows = []
    for s in range(sessions):
        for label in (1, 0):
            for i in range(per_label):
                pk = 100.0 if label == 1 else 2.0
                if label == 0 and i < bad_label0_high:
                    pk = 100.0
                if label == 1 and i < bad_label1_low:
                    pk = 2.0
                raw = {"hz": 1000.0, "peakiness": pk, "pNorm": 0.5, "rNorm": 0.5, "riseRatio": 1.5,
                       "mNorm": 0.5, "penalty": 1.0, "hasOtherLane": False, "lrRatio": 0.0,
                       "nearMags": [0.1] * 5 + [1.0] + [0.1] * 5}
                rows.append({"session_id": "s%02d" % s, "source": "real", "label": label, "raw": raw,
                             "features": ref.raw_features(raw), "score": rnd.random()})
    return rows


class AssistFixtures(TempDirCase):
    """Shared plumbing: a shadow weights file, and what export_assist needs around it."""

    def setUp(self):
        super().setUp()
        self.shadow = os.path.join(self.tmp, "candidate-real-v1.json")
        write_json(self.shadow, separating_weights())
        self.dsha = "d" * 64
        self.meta = {"dataset_sha256": self.dsha, "weights_sha256": gate.sha256_file(self.shadow)}

    def manifest(self, rows):
        return {"dataset_sha256": self.dsha, "sources": {"real": len(rows)}, "rows": len(rows)}

    def shadow_report(self, rows):
        """The eval report of the SHADOW file, as evaluate.py writes it."""
        return evaluate.evaluate(rows, ref.load_weights(self.shadow), self.shadow, self.dsha)

    def export(self, rows, out=None, mutate_meta=None, mutate_report=None):
        out = out or os.path.join(self.tmp, "out", "candidate-real-v1-assist.json")
        meta = copy.deepcopy(self.meta)
        if mutate_meta:
            mutate_meta(meta)
        report = self.shadow_report(rows)
        if mutate_report:
            mutate_report(report)
        fails = export_assist.export_assist(rows, self.shadow, self.dsha, self.manifest(rows), meta,
                                            report, out)
        return fails, out


class AssistGateThresholds(unittest.TestCase):
    def test_no_existing_threshold_was_loosened(self):
        t = gate.THRESHOLDS
        want = {"min_rows": 300, "min_sessions": 6, "min_heldout_sessions": 2, "min_heldout_rows": 60,
                "min_heldout_per_label": 30, "ci_lower_over_baseline": 0.0, "min_auc": 0.80,
                "auc_margin_over_baseline": 0.05, "retention": 0.95, "min_reject_label0": 0.30,
                "min_heldout_retention_at_train_threshold": 0.90,
                "min_heldout_reject_at_train_threshold": 0.30}
        for k, v in want.items():
            self.assertEqual(t[k], v, k)
        self.assertEqual(t["assist_min_precision"], 0.95)
        self.assertEqual(t["assist_min_boost_rows"], 60)


class AssistGate(AssistFixtures):
    def good(self):
        """(report, weights path) of an assist model that passes both gates."""
        rows = separable_rows()
        fails, out = self.export(rows)
        self.assertEqual(fails, [])
        return read_json(out[:-5] + ".eval-report.json"), out

    def test_a_good_assist_export_passes_both_gates_and_writes_the_siblings(self):
        report, out = self.good()
        stem = out[:-5]
        for suffix in (".eval-report.json", ".manifest.json", ".meta.json"):
            self.assertTrue(os.path.isfile(stem + suffix), suffix)
        doc = read_json(out)
        self.assertEqual(doc["authority"], "assist")
        # the threshold is the TRAIN-side one the shadow evaluation wrote, not a hand-supplied number
        self.assertEqual(doc["assist_threshold"], self.shadow_report(separable_rows())["assist_threshold_train"])
        self.assertEqual(report["assist_threshold_train"], doc["assist_threshold"])
        self.assertEqual(report["derived_from_weights_sha256"], gate.sha256_file(self.shadow))
        self.assertEqual(report["weights_sha256"], gate.sha256_file(out))
        self.assertGreaterEqual(report["assist"]["heldout"]["boost_rows"], 60)
        self.assertEqual(report["assist"]["heldout"]["precision"], 1.0)
        meta = read_json(stem + ".meta.json")
        self.assertEqual(meta["weights_sha256"], gate.sha256_file(out))
        self.assertEqual(meta["derived_from_weights_sha256"], gate.sha256_file(self.shadow))
        self.assertEqual(gate.check_files_for("assist", stem + ".eval-report.json", out,
                                              stem + ".manifest.json", stem + ".meta.json"), [])
        # the shadow file itself was not touched
        self.assertNotIn("authority", read_json(self.shadow))

    def test_the_forward_pass_is_identical_with_and_without_the_authority_fields(self):
        _, out = self.good()
        a, b = ref.load_weights(self.shadow), ref.load_weights(out)
        for pk in (2.0, 10.0, 100.0):
            raw = separable_rows(1, 1)[0]["raw"]
            raw = dict(raw, peakiness=pk)
            self.assertEqual(ref.score(a, raw), ref.score(b, raw))

    def test_precision_below_the_floor_refuses_and_leaves_nothing_on_disk(self):
        # 4 of every 20 label-1 rows look shallow, 3 of 20 label-0 rows look like howls:
        # boosted held-out rows are 3 false per 20 true -> precision 0.87 < 0.95
        rows = separable_rows(bad_label0_high=3)
        fails, out = self.export(rows)
        self.assertTrue(any("no train-side assist threshold" in f for f in fails), fails)
        self.assertFalse(os.path.exists(out))
        self.assertFalse(os.path.exists(os.path.dirname(out)))

    def test_fewer_than_sixty_boosted_heldout_rows_refuses(self):
        rows = separable_rows(per_label=20, bad_label1_low=15)    # only 5 label-1 rows per session reach 0.9
        fails, out = self.export(rows)
        self.assertTrue(any("would be boosted (need >= 60)" in f for f in fails), fails)
        self.assertFalse(os.path.exists(out))

    def test_the_shadow_gate_still_applies_to_an_assist_export(self):
        rows = separable_rows()
        for r in rows:
            r["source"] = "synthetic"
        fails, out = self.export(rows)
        self.assertTrue(any("not all real" in f for f in fails), fails)
        self.assertFalse(os.path.exists(out))

    def test_a_report_without_a_valid_train_side_threshold_is_refused_before_anything_is_written(self):
        rows = separable_rows()
        for bad in (0.49, 1.01, float("nan"), float("inf"), -1.0, None, "0.9", True):
            fails, out = self.export(rows, mutate_report=lambda r, b=bad: r.update(assist_threshold_train=b))
            self.assertTrue(any("no train-side assist threshold" in f for f in fails), (bad, fails))
            self.assertFalse(os.path.exists(os.path.dirname(out)))
        fails, out = self.export(rows, mutate_report=lambda r: r.pop("assist_threshold_train"))
        self.assertTrue(any("no train-side assist threshold" in f for f in fails), fails)

    def test_the_threshold_comes_from_the_train_side_only(self):
        rows = separable_rows()
        rep = self.shadow_report(rows)
        held = set(rep["split"]["heldout_sessions"])
        wts = ref.load_weights(self.shadow)
        train_scores = [ref.score(wts, r["raw"]) for r in rows if r["session_id"] not in held]
        train_labels = [r["label"] for r in rows if r["session_id"] not in held]
        self.assertEqual(rep["assist_threshold_train"],
                         evaluate.suggest_assist_threshold(train_scores, train_labels))
        self.assertIsNotNone(rep["assist_threshold_train"])
        # spoiling the held-out rows cannot move it
        spoiled = [dict(r, label=0) if r["session_id"] in held else r for r in rows]
        self.assertEqual(self.shadow_report(spoiled)["assist_threshold_train"], rep["assist_threshold_train"])

    def test_a_meta_that_does_not_belong_to_the_weights_is_refused(self):
        rows = separable_rows()
        for what, mutate in (("wrong sha", lambda m: m.update(weights_sha256="e" * 64)),
                             ("no sha", lambda m: m.pop("weights_sha256")),
                             ("not hex", lambda m: m.update(weights_sha256="zz")),
                             ("not a string", lambda m: m.update(weights_sha256=None))):
            fails, out = self.export(rows, mutate_meta=mutate)
            self.assertTrue(any("training metadata" in f and "weights" in f for f in fails), (what, fails))
            self.assertFalse(os.path.exists(os.path.dirname(out)), what)

    def test_a_shadow_report_for_other_weights_or_another_dataset_is_refused(self):
        rows = separable_rows()
        for key, text in (("weights_sha256", "evaluation report was made for different weights"),
                          ("dataset_sha256", "evaluation report was made on a different dataset")):
            fails, out = self.export(rows, mutate_report=lambda r, k=key: r.update({k: "e" * 64}))
            self.assertTrue(any(text in f for f in fails), (key, fails))
            self.assertFalse(os.path.exists(os.path.dirname(out)))
            fails, out = self.export(rows, mutate_report=lambda r, k=key: r.pop(k))
            self.assertTrue(any(text in f for f in fails), (key, "missing", fails))
            self.assertFalse(os.path.exists(os.path.dirname(out)))

    def test_untrained_and_synthetic_ids_can_never_be_exported_as_assist(self):
        rows = separable_rows()
        for name in ("untrained-x", "synthetic-bootstrap-v9"):
            write_json(self.shadow, separating_weights(name))
            fails, out = self.export(rows)
            self.assertTrue(any("can never carry authority assist" in f for f in fails), (name, fails))
            self.assertFalse(os.path.exists(os.path.dirname(out)))

    def test_an_input_that_is_already_assist_is_refused(self):
        doc = separating_weights()
        doc["authority"] = "assist"
        write_json(self.shadow, doc)
        fails, _ = self.export(separable_rows())
        self.assertTrue(any("not a shadow model" in f for f in fails), fails)

    def test_check_assist_fails_closed_one_condition_at_a_time(self):
        report, out = self.good()
        meta0 = read_json(out[:-5] + ".meta.json")

        def fails_for(mutate_report=None, mutate_weights=None, mutate_meta=None):
            r = copy.deepcopy(report)
            m = copy.deepcopy(meta0)
            if mutate_meta:
                mutate_meta(m)
            if mutate_report:
                mutate_report(r)
            path = out
            if mutate_weights:
                doc = read_json(out)
                mutate_weights(doc)
                path = os.path.join(self.tmp, "mutated.json")
                write_json(path, doc)
                r["weights_sha256"] = gate.sha256_file(path)      # keep the hash honest: test ONE thing
            return gate.check_assist(r, path, m)

        self.assertEqual(fails_for(), [])
        self.assertTrue(any("different weights" in f for f in fails_for(lambda r: r.update(weights_sha256="0" * 64))))
        # the links between the assist file, the shadow file it came from, the report and the metadata
        self.assertTrue(any("derived_from_weights_sha256" in f and "report" in f
                            for f in fails_for(lambda r: r.pop("derived_from_weights_sha256"))))
        self.assertTrue(any("derived_from_weights_sha256" in f and "metadata" in f
                            for f in fails_for(mutate_meta=lambda m: m.pop("derived_from_weights_sha256"))))
        self.assertTrue(any("does not match" in f and "derived_from_weights_sha256" in f
                            for f in fails_for(lambda r: r.update(derived_from_weights_sha256="e" * 64))))
        self.assertTrue(any("derived_from_weights_sha256" in f for f in fails_for(
            mutate_meta=lambda m: m.update(derived_from_weights_sha256="nothex"))))
        self.assertTrue(any("is the assist file itself" in f for f in fails_for(
            lambda r: r.update(derived_from_weights_sha256=r["weights_sha256"]),
            mutate_meta=lambda m: m.update(derived_from_weights_sha256=m["weights_sha256"]))))
        self.assertTrue(any("assist_threshold_train" in f and "missing" in f
                            for f in fails_for(lambda r: r.pop("assist_threshold_train"))))
        self.assertTrue(any("assist_threshold_train" in f and "weights file says" in f
                            for f in fails_for(lambda r: r.update(assist_threshold_train=0.55))))
        self.assertTrue(any("training metadata is mandatory" in f for f in gate.check_assist(report, out, None)))
        self.assertTrue(any("missing field assist" in f for f in fails_for(lambda r: r.pop("assist"))))
        self.assertTrue(any("does not declare authority" in f
                            for f in fails_for(mutate_weights=lambda d: d.pop("authority"))))
        self.assertTrue(any("does not declare authority" in f
                            for f in fails_for(mutate_weights=lambda d: d.update(authority="shadow"))))
        self.assertTrue(any("assist_threshold" in f and "not a number" in f
                            for f in fails_for(mutate_weights=lambda d: d.pop("assist_threshold"))))
        self.assertTrue(any("measured at threshold" in f
                            for f in fails_for(lambda r: r["assist"].update(threshold=0.8))))
        self.assertTrue(any("held-out precision" in f for f in fails_for(
            lambda r: r["assist"]["heldout"].update(precision=0.949, boost_label1=0))))     # also inconsistent
        self.assertTrue(any("would be boosted" in f for f in fails_for(
            lambda r: r["assist"]["heldout"].update(boost_rows=59, boost_label1=59, precision=1.0))))
        self.assertTrue(any("does not equal" in f for f in fails_for(
            lambda r: r["assist"]["heldout"].update(precision=0.99))))
        for key in ("boost_rows", "boost_label1", "precision"):
            self.assertTrue(any("missing field assist.heldout." + key in f for f in fails_for(
                lambda r, k=key: r["assist"]["heldout"].pop(k))), key)
        for bad in (float("nan"), None, "0.99", True):
            self.assertTrue(fails_for(lambda r, b=bad: r["assist"]["heldout"].update(precision=b)), bad)

    def test_cli_for_assist_exit_codes(self):
        report, out = self.good()
        stem = out[:-5]
        args = ["--for", "assist", "--report", stem + ".eval-report.json", "--weights", out,
                "--manifest", stem + ".manifest.json", "--meta", stem + ".meta.json"]
        with contextlib.redirect_stdout(io.StringIO()) as o:
            self.assertEqual(gate.main(args), 0)
        self.assertIn("ASSIST GATE PASSED", o.getvalue())
        # the same files pass the default (shadow) gate too; a shadow-only file does not pass --for assist
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(gate.main(args[2:]), 0)
            shadow_args = ["--for", "assist", "--report", stem + ".eval-report.json", "--weights", self.shadow,
                           "--manifest", stem + ".manifest.json", "--meta", stem + ".meta.json"]
            self.assertEqual(gate.main(shadow_args), 1)


class AssistCommandLine(AssistFixtures):
    """The commands the README tells a human to type, run end to end on a tiny dataset."""

    def write_inputs(self, rows):
        dpath = os.path.join(self.tmp, "dataset.jsonl")
        with open(dpath, "w", encoding="utf-8", newline=chr(10)) as fh:
            for r in rows:
                fh.write(json.dumps(r) + chr(10))
        real = ds.sha256_file(dpath)
        mpath = os.path.join(self.tmp, "manifest.json")
        write_json(mpath, {"dataset_sha256": real, "sources": {"real": len(rows)}, "rows": len(rows)})
        meta = os.path.join(self.tmp, "candidate-real-v1.meta.json")
        write_json(meta, {"dataset_sha256": real, "weights_sha256": gate.sha256_file(self.shadow)})
        return dpath, mpath, meta

    def shadow_report_file(self, dpath, name="shadow-report.json"):
        rpath = os.path.join(self.tmp, name)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(evaluate.main(["--dataset", dpath, "--weights", self.shadow, "--out", rpath]), 0)
        return rpath

    def test_evaluate_prints_a_suggestion_for_a_shadow_file_and_the_assist_line_for_an_assist_file(self):
        dpath, mpath, meta = self.write_inputs(separable_rows())
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(evaluate.main(["--dataset", dpath, "--weights", self.shadow,
                                            "--out", os.path.join(self.tmp, "r.json")]), 0)
        self.assertIn("weights declare no assist authority; train-side threshold", out.getvalue())
        self.assertNotIn("train-side threshold with precision >= 0.95: none", out.getvalue())
        outp = os.path.join(self.tmp, "x", "candidate-real-v1-assist.json")
        rpath = self.shadow_report_file(dpath)
        with contextlib.redirect_stdout(io.StringIO()) as o2:
            self.assertEqual(export_assist.main(["--dataset", dpath, "--manifest", mpath, "--meta", meta,
                                                 "--weights", self.shadow, "--report", rpath, "--out", outp]), 0)
        self.assertIn("ASSIST EXPORT OK", o2.getvalue())
        thr = read_json(rpath)["assist_threshold_train"]
        with contextlib.redirect_stdout(io.StringIO()) as o3:
            self.assertEqual(evaluate.main(["--dataset", dpath, "--weights", outp,
                                            "--out", os.path.join(self.tmp, "r2.json")]), 0)
        self.assertIn("assist at threshold %.4f: held-out boosted" % thr, o3.getvalue())

    def test_export_assist_cli_exit_codes_and_the_gate_cli_on_its_output(self):
        dpath, mpath, meta = self.write_inputs(separable_rows())
        outp = os.path.join(self.tmp, "y", "candidate-real-v1-assist.json")
        rpath = self.shadow_report_file(dpath)
        base = ["--dataset", dpath, "--manifest", mpath, "--meta", meta, "--weights", self.shadow,
                "--report", rpath, "--out", outp]
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):                    # there is no --threshold any more
                export_assist.main(base + ["--threshold", "0.9"])
            self.assertFalse(os.path.exists(outp))
            self.assertEqual(export_assist.main(base), 0)
        stem = outp[:-5]
        with contextlib.redirect_stdout(io.StringIO()) as o:
            self.assertEqual(gate.main(["--for", "assist", "--report", stem + ".eval-report.json", "--weights", outp,
                                        "--manifest", stem + ".manifest.json", "--meta", stem + ".meta.json"]), 0)
        self.assertIn("ASSIST GATE PASSED", o.getvalue())
        # a meta from another model: refused with exit 1, nothing left behind
        bad_meta = os.path.join(self.tmp, "other.meta.json")
        write_json(bad_meta, {"dataset_sha256": ds.sha256_file(dpath), "weights_sha256": "e" * 64})
        outb = os.path.join(self.tmp, "w", "candidate-real-v1-assist.json")
        with contextlib.redirect_stdout(io.StringIO()) as ob:
            self.assertEqual(export_assist.main(["--dataset", dpath, "--manifest", mpath, "--meta", bad_meta,
                                                 "--weights", self.shadow, "--report", rpath, "--out", outb]), 1)
        self.assertIn("ASSIST EXPORT REFUSED", ob.getvalue())
        self.assertFalse(os.path.exists(outb))
        # a dataset where the network would boost false howls too: refused with exit 1, nothing left behind,
        # and the refusal does not print held-out numbers (the threshold is not tunable by retrying)
        dpath2, mpath2, meta2 = self.write_inputs(separable_rows(bad_label0_high=3))
        outp2 = os.path.join(self.tmp, "z", "candidate-real-v1-assist.json")
        rpath2 = self.shadow_report_file(dpath2, "shadow-report2.json")
        with contextlib.redirect_stdout(io.StringIO()) as o4:
            self.assertEqual(export_assist.main(["--dataset", dpath2, "--manifest", mpath2, "--meta", meta2,
                                                 "--weights", self.shadow, "--report", rpath2,
                                                 "--out", outp2]), 1)
        self.assertIn("ASSIST EXPORT REFUSED", o4.getvalue())
        self.assertFalse(os.path.exists(outp2))
        # precision / row-count refusals from the held-out gate print no numbers
        dpath3, mpath3, meta3 = self.write_inputs(separable_rows(per_label=20, bad_label1_low=15))
        rpath3 = self.shadow_report_file(dpath3, "shadow-report3.json")
        outp3 = os.path.join(self.tmp, "v", "candidate-real-v1-assist.json")
        with contextlib.redirect_stdout(io.StringIO()) as o5:
            self.assertEqual(export_assist.main(["--dataset", dpath3, "--manifest", mpath3, "--meta", meta3,
                                                 "--weights", self.shadow, "--report", rpath3, "--out", outp3]), 1)
        self.assertIn("held-out assist condition not met", o5.getvalue())
        self.assertNotIn("need >= 60", o5.getvalue())
        self.assertNotRegex(o5.getvalue(), r"only \d+ held-out")


class DeclaredAuthority(unittest.TestCase):
    def test_only_a_file_that_says_assist_with_a_valid_threshold_is_assist(self):
        self.assertEqual(gate.declared_authority({"authority": "assist", "assist_threshold": 0.9}), "assist")
        for doc in ({}, {"authority": "shadow", "assist_threshold": 0.9}, {"authority": "assist"},
                    {"authority": "ASSIST", "assist_threshold": 0.9}, {"authority": "assist", "assist_threshold": 0.4},
                    {"authority": "assist", "assist_threshold": 1.5}, {"authority": "assist", "assist_threshold": "0.9"},
                    {"authority": "assist", "assist_threshold": True}, {"authority": "assist", "assist_threshold": float("nan")},
                    {"authority": 1}, None, []):
            self.assertEqual(gate.declared_authority(doc), "shadow", doc)


class AssistMetrics(unittest.TestCase):
    def test_assist_at_threshold_hand_computed(self):
        m = evaluate.assist_at_threshold([0.99, 0.95, 0.9, 0.5, None, float("nan")], [1, 1, 0, 1, 1, 1], 0.9)
        self.assertEqual(m, {"boost_rows": 3, "boost_label1": 2, "precision": 2 / 3})
        self.assertIsNone(evaluate.assist_at_threshold([0.1], [1], 0.9)["precision"])

    def test_the_report_has_no_threshold_for_a_shadow_file(self):
        rep = evaluate.evaluate(separable_rows(), separating_weights(), SYN_WEIGHTS, "0" * 64)
        self.assertEqual(rep["assist"], {"threshold": None})

    def test_suggestion_is_the_lowest_threshold_with_enough_precision(self):
        scores = [0.97, 0.96, 0.95, 0.80, 0.60, 0.55]
        labels = [1, 1, 1, 0, 1, 0]
        self.assertEqual(evaluate.suggest_assist_threshold(scores, labels), 0.95)
        self.assertEqual(evaluate.suggest_assist_threshold(scores, labels, precision=0.7), 0.60)
        self.assertIsNone(evaluate.suggest_assist_threshold([0.2, 0.3], [1, 1]))      # below the accepted range
        self.assertIsNone(evaluate.suggest_assist_threshold([0.9, 0.8], [0, 0]))


class AssistEmbeddedModelGate(AssistFixtures):
    def test_an_assist_model_with_only_a_shadow_report_fails(self):
        rows = separable_rows()
        fails, out = self.export(rows)
        self.assertEqual(fails, [])
        d = os.path.join(self.tmp, "embed")
        os.makedirs(d)
        stem = os.path.basename(out)[:-5]
        shutil.copy(out, d)
        for suffix in (".manifest.json", ".meta.json"):
            shutil.copy(out[:-5] + suffix, d)
        # a shadow-style report: made for the SHADOW file (so its hash differs) and with no assist block
        shadow_report = evaluate.evaluate(rows, ref.load_weights(self.shadow), self.shadow, self.dsha)
        write_json(os.path.join(d, stem + ".eval-report.json"), shadow_report)
        problems = check_embedded_models.check_models_dir(d)
        self.assertTrue(any("gate (assist)" in p for p in problems), problems)

    def test_an_assist_model_with_its_passing_assist_report_is_allowed(self):
        fails, out = self.export(separable_rows())
        self.assertEqual(fails, [])
        d = os.path.join(self.tmp, "embed")
        os.makedirs(d)
        for suffix in (".json", ".eval-report.json", ".manifest.json", ".meta.json"):
            shutil.copy(out[:-5] + suffix, d)
        self.assertEqual(check_embedded_models.check_models_dir(d), [])
        # flip one byte of authority-relevant content: the report no longer belongs to the file
        p = os.path.join(d, os.path.basename(out))
        doc = read_json(p)
        doc["assist_threshold"] = 0.91
        write_json(p, doc)
        self.assertTrue(any("sha256 mismatch" in x or "different weights" in x
                            for x in check_embedded_models.check_models_dir(d)))

    def test_an_assist_model_whose_metadata_names_no_shadow_parent_is_not_allowed(self):
        fails, out = self.export(separable_rows())
        self.assertEqual(fails, [])
        d = os.path.join(self.tmp, "embed2")
        os.makedirs(d)
        for suffix in (".json", ".eval-report.json", ".manifest.json", ".meta.json"):
            shutil.copy(out[:-5] + suffix, d)
        mp = os.path.join(d, os.path.basename(out)[:-5] + ".meta.json")
        meta = read_json(mp)
        meta.pop("derived_from_weights_sha256")
        write_json(mp, meta)
        self.assertTrue(any("derived_from_weights_sha256" in p for p in check_embedded_models.check_models_dir(d)))

    def test_untrained_and_synthetic_models_can_never_be_assist(self):
        for name in ("untrained-fixture-v1", "untrained-evil", "synthetic-bootstrap-v0"):
            doc = separating_weights(name)
            doc.update(authority="assist", assist_threshold=0.9)
            d = os.path.join(self.tmp, name)
            os.makedirs(d)
            write_json(os.path.join(d, "m.json"), doc)
            problems = check_embedded_models.check_models_dir(d)
            self.assertTrue(any("must stay shadow" in p for p in problems), (name, problems))

    def test_the_pinned_placeholder_with_an_authority_added_fails(self):
        doc = read_json(os.path.join(ROOT, "models", "candidate-classifier-untrained-v1.json"))
        doc["authority"] = "assist"
        doc["assist_threshold"] = 0.9
        write_json(os.path.join(self.tmp, "p.json"), doc)
        self.assertTrue(check_embedded_models.check_models_dir(self.tmp))

    def test_unknown_authority_text_and_a_missing_threshold_fail(self):
        for extra, fragment in (({"authority": "boss"}, "neither"),
                                ({"authority": "assist"}, "without a valid assist_threshold"),
                                ({"authority": "assist", "assist_threshold": 0.2}, "without a valid assist_threshold")):
            d = os.path.join(self.tmp, fragment[:5] + str(len(extra)) + str(extra.get("assist_threshold")))
            os.makedirs(d)
            write_json(os.path.join(d, "m.json"), dict(separating_weights(), **extra))
            self.assertTrue(any(fragment in p for p in check_embedded_models.check_models_dir(d)), extra)

    def test_the_embedded_model_today_is_shadow(self):
        doc = read_json(os.path.join(ROOT, "models", "candidate-classifier-untrained-v1.json"))
        self.assertEqual(gate.declared_authority(doc), "shadow")
        self.assertEqual(doc.get("authority", "shadow"), "shadow")


class NnAssistRowsInTheDataset(TempDirCase):
    """Decision D8: a placement the detector chose and the network only deepened is kept
    (tagged), every other network / llm / human placement is still skipped."""

    def events_with_assist(self, author, nn_assist):
        events = read_events(os.path.join(FIX, "session-schema4-authors.jsonl"))
        out = copy.deepcopy(events)
        for e in out:
            if e.get("ev") == "notch_set" and e.get("author") == "network":
                e["author"] = author
                if nn_assist is None:
                    e.pop("nn_assist", None)
                else:
                    e["nn_assist"] = nn_assist
        return out

    def test_a_network_deepened_placement_is_a_tagged_row_and_counted_apart(self):
        rows, _, stats = ds.build_session(self.events_with_assist("network", "depth"), "sx")
        self.assertEqual(len(rows), 2)
        self.assertEqual(sorted(bool(r.get("nn_assist")) for r in rows), [False, True])
        self.assertEqual(stats["nn_assist_rows"], 1)
        self.assertEqual(stats["skipped_other_author"], 1)       # the llm one

    def test_memory_attribution_is_treated_exactly_like_depth(self):
        # the start came from a room-memory entry a network-deepened notch earned
        rows, _, stats = ds.build_session(self.events_with_assist("network", "memory"), "sx")
        self.assertEqual(len(rows), 2)
        self.assertEqual(sorted(bool(r.get("nn_assist")) for r in rows), [False, True])
        self.assertEqual(stats["nn_assist_rows"], 1)
        self.assertEqual(stats["skipped_other_author"], 1)
        for tag in ("Memory", "memory ", "room"):
            self.assertEqual(ds.build_session(self.events_with_assist("network", tag), "sx")[2]["nn_assist_rows"], 0)

    def test_a_network_line_without_the_tag_or_with_another_tag_is_still_skipped(self):
        for tag in (None, "persist", "other"):
            rows, _, stats = ds.build_session(self.events_with_assist("network", tag), "sx")
            self.assertEqual(len(rows), 1, tag)
            self.assertEqual(stats["nn_assist_rows"], 0)
            self.assertEqual(stats["skipped_other_author"], 2)

    def test_the_tag_alone_on_another_author_does_not_count(self):
        rows, _, stats = ds.build_session(self.events_with_assist("llm", "depth"), "sx")
        self.assertEqual(len(rows), 1)
        self.assertEqual(stats["nn_assist_rows"], 0)

    def test_manifest_and_cli_report_the_count(self):
        events = self.events_with_assist("network", "depth")
        p = os.path.join(self.tmp, "a.jsonl")
        with open(p, "w", encoding="utf-8", newline="\n") as fh:
            for e in events:
                fh.write(json.dumps(e) + "\n")
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(ds.main(["--out", os.path.join(self.tmp, "o"), p]), 0)
        self.assertIn("the network boosted (kept, tagged nn_assist) 1", out.getvalue())
        self.assertEqual(read_json(os.path.join(self.tmp, "o", "manifest.json"))["nn_assist_rows"], 1)

    def test_logs_without_any_assist_give_the_same_rows_and_a_zero_count(self):
        m = ds.build_dataset([os.path.join(FIX, "session-nn-dataset.jsonl")], self.tmp)
        self.assertEqual(m["nn_assist_rows"], 0)
        for r in ds.read_rows(os.path.join(self.tmp, "dataset.jsonl")):
            self.assertNotIn("nn_assist", r)


def load_copilot():
    """tools/copilot/copilot.py by path: `copilot` alone resolves to the tools/copilot directory."""
    import importlib.util
    spec = importlib.util.spec_from_file_location("copilot_cli", os.path.join(ROOT, "tools", "copilot", "copilot.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class NnAssistInLogstatsAndCopilot(unittest.TestCase):
    """Decision D8 for the readers: the boosted notch is the detector's placement, but its
    starting depth is not the detector's loop-gain evidence."""

    def events(self, retune_author=None, tag="depth"):
        ev = [{"ev": "session_start", "t": 0, "log_schema": 4, "ai_mode": "act", "nn_authority": "assist"},
              {"ev": "tuning", "t": 1, "slot": 0, "depth_db": -12},
              {"ev": "notch_set", "t": 100, "slot": 0, "lane": 0, "index": 0, "hz": 1000.0, "origin": "detector",
               "depth_db": -12, "author": "network", "nid": 1, "nn_assist": tag, "score": 0.8}]
        if retune_author:
            ev.append({"ev": "notch_retune", "t": 400, "slot": 0, "lane": 0, "index": 0, "depth_db": -12,
                       "author": retune_author, "nid": 1})
        return ev

    def test_logstats_marks_the_notch_and_starts_the_detector_depth_empty(self):
        s = logstats.summarise(self.events())
        n = s["notches"][0]
        self.assertEqual((n["author"], n["nn_assist"], n["depth_db"], n["deepest_db"]), ("network", "depth", -12, -12))
        self.assertIsNone(n["detector_deepest_db"])
        self.assertEqual(s["nn_assist_placements"], 1)
        self.assertEqual(s["nn_authority"], "assist")
        self.assertEqual(s["author_placements"], {"network": 1})

    def test_memory_attribution_reads_exactly_like_depth_in_logstats_and_copilot(self):
        copilot = load_copilot()
        for retune, want_deepest in ((None, None), ("detector", -12)):
            a = logstats.summarise(self.events(retune, "depth"))
            b = logstats.summarise(self.events(retune, "memory"))
            self.assertEqual(b["nn_assist_placements"], 1)
            self.assertEqual(b["notches"][0]["nn_assist"], "memory")
            self.assertEqual(b["notches"][0]["detector_deepest_db"], want_deepest)
            self.assertEqual(a["notches"][0]["detector_deepest_db"], b["notches"][0]["detector_deepest_db"])
            self.assertEqual(a["author_placements"], b["author_placements"])
        n = logstats.summarise(self.events(None, "memory"))["notches"][0]
        self.assertTrue(copilot._by_detector(n))
        # the ceiling rule ignores a memory-attributed starting depth too
        self.assertNotIn("ceiling", [f["code"] for f in copilot.findings(self.events(None, "memory"))])
        ev = self.events("detector", "memory")
        ev[2]["depth_db"] = -6
        ev[3]["depth_db"] = -12
        self.assertIn("ceiling", [f["code"] for f in copilot.findings(ev)])

    def test_a_detector_retune_fills_the_detector_depth(self):
        n = logstats.summarise(self.events("detector"))["notches"][0]
        self.assertEqual(n["detector_deepest_db"], -12)

    def test_an_ordinary_notch_is_unchanged(self):
        ev = self.events()
        ev[2].pop("nn_assist")
        ev[2]["author"] = "detector"
        n = logstats.summarise(ev)["notches"][0]
        self.assertEqual((n["nn_assist"], n["detector_deepest_db"]), (None, -12))

    def test_copilot_counts_the_network_deepened_notch_as_a_detector_placement(self):
        copilot = load_copilot()
        n = logstats.summarise(self.events())["notches"][0]
        self.assertTrue(copilot._by_detector(n))
        n["nn_assist"] = None
        self.assertFalse(copilot._by_detector(n))
        n["nn_assist"] = "depth"
        n["origin"] = "preset"
        self.assertFalse(copilot._by_detector(n))

    def test_the_ceiling_rule_does_not_fire_on_the_networks_starting_depth(self):
        copilot = load_copilot()
        # the notch started at the slider ceiling (-12) only because the network put it there
        codes = [f["code"] for f in copilot.findings(self.events())]
        self.assertNotIn("ceiling", codes)
        # the same notch reaching -12 by a detector retune IS loop-gain evidence
        ev = self.events("detector")
        ev[2]["depth_db"] = -6
        ev[3]["depth_db"] = -12
        self.assertIn("ceiling", [f["code"] for f in copilot.findings(ev)])


if __name__ == "__main__":
    unittest.main(verbosity=1)


class LlmActInTheLogReaders(TempDirCase):
    """Lane L3c: an autonomous deepen is an llm-authored retune of a DETECTOR notch. It is the AI's
    action, not the detector's evidence (D8): it must not move the detector depth and the notch must
    stay one detector training row. `ai_decision` source "autonomous" and the `ai_mode` demotion
    line are AI events the readers count and otherwise ignore."""

    def events(self):
        base, _ = ds.load_events(os.path.join(FIX, "session-schema4-authors.jsonl"))
        placed = [e for e in base if e.get("ev") == "notch_set" and e.get("nid") == 1][0]
        verdict = [e for e in base if e.get("ev") == "verdict" and e.get("index") == 0][0]
        return [
            dict(base[0], ai_mode="act"),
            placed,
            {"ev": "ai_decision", "t": 1500, "decision": "applied", "source": "autonomous", "tool": "deepen",
             "id": 1, "slot": 0, "lane": 0, "index": 0, "from_db": -6, "to_db": -12},
            {"ev": "notch_retune", "t": 1500, "slot": 0, "lane": 0, "index": 0, "depth_db": -12,
             "author": "llm", "nid": 1},
            {"ev": "ai_mode", "t": 1800, "from": "act", "to": "suggest", "cause": "human_undos"},
            verdict,
        ]

    def test_logstats_keeps_the_detector_depth_and_counts_the_ai_lines(self):
        s = logstats.summarise(self.events())
        n = s["notches"][0]
        self.assertEqual((n["depth_db"], n["deepest_db"], n["detector_deepest_db"]), (-12, -12, -6))
        self.assertEqual(n["author"], "detector")
        self.assertEqual(n["retunes"], 1)
        self.assertEqual(s["author_placements"], {"detector": 1})

    def test_the_notch_is_still_exactly_one_detector_dataset_row(self):
        path = os.path.join(self.tmp, "session-l3c.jsonl")
        with open(path, "w", encoding="utf-8") as f:
            for e in self.events():
                f.write(json.dumps(e) + "\n")
        m = ds.build_dataset([path], self.tmp)
        rows = ds.read_rows(os.path.join(self.tmp, "dataset.jsonl"))
        self.assertEqual(len(rows), 1)
        self.assertEqual(m["skipped_other_author"], 0)
        self.assertEqual(rows[0]["label"], 1)
