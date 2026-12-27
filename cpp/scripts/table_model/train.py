"""Training the table models and turning them into src/text_recognition/table_{extent,caption,column,row}_model.inc.

The measurements come from the application itself (jietuba_table_tool build), so training and the shipped code
never disagree about a feature. Labels come from the answer's cell boxes: each segment belongs to the cell its centre
falls in.
- extent (--kind extent): a visual row belongs to the table when any of its text falls in a cell; titles, captions
  and notes around the table do not.
- caption (--kind caption): a row just above the table is its title when its text lies in the answer's title box, a
  row just below is its note when it lies in the note box (answers from --context collection); others are not.
- columns (--kind columns): a place parts two columns when it is the nearest one with the words of the answer's
  columns on either side of it.
- rows (--kind rows): two visual rows of the table, a few apart at most, join when both hold text of one table row and
  part when the lower row's table rows all come after the upper row's. Pairs with unplaced text are left out.

  python train.py fit --kind K --traces T.jsonl... --model M.pkl [--val-frac 0.2]
  python train.py oracle --kind K --traces T.jsonl --out G.json          the answer's own decisions for the tool's
                                                                         --given options, as an upper bound
  python train.py export --model M.pkl --names N.txt --out table_row_model.inc
  python train.py check --kind K --model M.pkl --traces T.jsonl...       the built tool scores as the model does
A trace file is the --out of jietuba_table_tool build; its keys are <folder name>/<image name>, and the answers
are found next to the images, under --root (default data/). pipeline.sh runs the whole training.
"""
import argparse
import hashlib
import json
import pickle
import sys
from pathlib import Path

import numpy as np

KIND = "rows"
# Feature positions (ROW_FEATURE_NAMES in table.cpp): the pair's rows the rules centred over a row span.
CENTRED_UPPER, CENTRED_LOWER = 50, 51
# The trees overrule the rules only with this much confidence (*_OVERRIDE_MARGIN in table.cpp).
MARGIN = 0.5


def decide(scores, rules):
    return np.where(np.asarray(rules) == 1, np.asarray(scores) >= -MARGIN, np.asarray(scores) >= MARGIN).astype(int)


PARAMETERS = dict(max_depth=5, max_iter=250, learning_rate=0.08, l2_regularization=1.0, random_state=0, early_stopping=False, max_features=0.3)


def load_traces(paths):
    for path in paths:
        for line in open(path, encoding="utf-8"):
            yield json.loads(line)


def cell_of(cells, x, y):
    best = None
    for c in cells:
        b = c.get("box")
        if b and b[0] <= x <= b[2] and b[1] <= y <= b[3]:
            area = (b[2] - b[0]) * (b[3] - b[1])
            if best is None or area < best[0]:
                best = (area, c)
    return best[1] if best else None


def pair_labels(trace, spec):
    rows, spanned = [], []  # per visual row: the answer rows of its single-row cells; whether it holds row-spanning text
    for segs in trace["rows"]:
        own, spans = set(), False
        for x0, y0, x1, y1, _ in segs:
            c = cell_of(spec["cells"], (x0 + x1) / 2, (y0 + y1) / 2)
            if c is not None and c["text"].strip():
                if c["rs"] == 1:
                    own.add(c["r"])
                else:
                    spans = True
        rows.append(own)
        spanned.append(spans)
    # Text the rules centred over a row span, rightly: the rows above and below it are two, and it is in neither.
    centred = {p["i"] for p in trace["pairs"] if p["f"][CENTRED_UPPER] == 1} | {p["j"] for p in trace["pairs"] if p["f"][CENTRED_LOWER] == 1}
    over = {m for m in centred if not rows[m] and spanned[m] and rows[m - 1] and rows[m + 1] and max(rows[m - 1]) < min(rows[m + 1])}
    out = []
    for p in trace["pairs"]:
        a, b = rows[p["i"]], rows[p["j"]]
        if a and b:
            out.append(1 if a & b else 0 if max(a) < min(b) else None)
        else:
            out.append(0 if (p["i"] in over and b) or (p["j"] in over and a) else None)
    return out


def column_labels(trace, spec):
    cells = [c for c in spec["cells"] if c.get("box")]
    if not cells:
        return [None] * len(trace["columns"])
    truth = []
    for c in range(spec["cols"] - 1):
        edges = [x["box"][2] for x in cells if x["c"] + x["cs"] - 1 == c] + [x["box"][0] for x in cells if x["c"] == c + 1]
        if edges:
            truth.append(float(np.median(edges)))
    truth.sort()
    placed = []  # word centre, answer column
    for x0, y0, x1, y1 in trace["words"]:
        c = cell_of(cells, (x0 + x1) / 2, (y0 + y1) / 2)
        if c is not None and c["cs"] == 1:
            placed.append(((x0 + x1) / 2, c["c"]))
    matches = []
    for i, column in enumerate(trace["columns"]):
        for j, x in enumerate(truth):
            wrong = sum((at < column["x"]) != (c <= j) for at, c in placed)
            fewer = min(sum(c == j for _, c in placed), sum(c == j + 1 for _, c in placed))
            if wrong <= max(1.0, 0.12 * fewer):
                matches.append((wrong, abs(column["x"] - x), i, j))
    out, used = [0] * len(trace["columns"]), set()
    for _, _, i, j in sorted(matches):
        if not out[i] and j not in used:
            out[i] = 1
            used.add(j)
    return out


def extent_labels(trace, spec):
    if not any("box" in c for c in spec["cells"]):
        return [None] * len(trace["all_rows"])
    return [int(any(cell_of(spec["cells"], (x0 + x1) / 2, (y0 + y1) / 2) is not None for x0, y0, x1, y1, _ in segs))
            for segs in trace["all_rows"]]


def caption_labels(trace, spec):
    if "outside" not in spec:
        return [None] * len(trace["captions"])
    out = []
    for c in trace["captions"]:
        target = spec.get("title" if c["above"] else "note")
        if not isinstance(target, dict):
            out.append(0)
            continue
        x0, y0, x1, y1 = target["box"]
        segs = trace["all_rows"][c["row"]]
        inside = sum(1 for a, b, cc, d, _ in segs if x0 - 3 <= (a + cc) / 2 <= x1 + 3 and y0 - 3 <= (b + d) / 2 <= y1 + 3)
        out.append(int(2 * inside >= len(segs)))
    return out


def for_tool(trace, values):
    """Decisions in the order of the tool's --given files: per visual row, or per consecutive two for the kind rows."""
    if KIND == "extent":
        return values
    out = [-1] * len(trace["all_rows"] if KIND == "caption" else trace["rows"])
    for item, v in zip(items(trace), values):
        if KIND == "caption":
            out[item["row"]] = v
        elif item["j"] == item["i"] + 1:
            out[item["i"]] = v
    return out


def items(trace):
    return {"rows": trace["pairs"], "extent": trace["extent"], "caption": trace["captions"], "columns": trace["columns"]}[KIND]


def labels_of(trace, spec):
    return {"rows": pair_labels, "extent": extent_labels, "caption": caption_labels, "columns": column_labels}[KIND](trace, spec)


def spec_for(key, root):
    folder, name = key.split("/")
    return json.loads((root / folder / f"{name}.json").read_text(encoding="utf-8"))


def group_of(key, spec):
    """Validation split unit: a web page (all its tables), or a synthetic image."""
    return spec.get("url") or key


SALT = ""


def in_validation(group, frac):
    h = int(hashlib.md5((SALT + group).encode("utf-8")).hexdigest()[:8], 16)
    return h / 0xFFFFFFFF < frac


def examples(traces, root, frac, part):
    """Feature rows, labels, the rules' decisions, and each row's source (trace file, real or synthetic)."""
    X, y, rules, sources = [], [], [], []
    for source, t in traces:
        spec = spec_for(t["key"], root)
        if (part == "val") != in_validation(group_of(t["key"], spec), frac):
            continue
        kind = "web" if spec.get("url") else "synthetic"
        for p, label in zip(items(t), labels_of(t, spec)):
            if label is None:
                continue
            X.append(p["f"]); y.append(label); rules.append(int(p.get("rules", 0))); sources.append(f"{source}:{kind}")
    return np.asarray(X, dtype=np.float32), np.asarray(y), np.asarray(rules), np.asarray(sources)


def tagged(paths):
    for path in paths:
        for t in load_traces([path]):
            yield path.stem, t


def fit(args):
    from sklearn.ensemble import HistGradientBoostingClassifier
    global SALT, KIND
    SALT = args.salt
    KIND = args.kind
    traces = list(tagged(args.traces))
    root = Path(args.root)
    Xt, yt, rt, _ = examples(traces, root, args.val_frac, "train")
    Xv, yv, rv, sv = examples(traces, root, args.val_frac, "val")
    for k in args.drop:
        Xt[:, k] = 0
        if len(yv): Xv[:, k] = 0
    params = dict(PARAMETERS)
    if args.trees: params["max_iter"] = args.trees
    if args.depth: params["max_depth"] = args.depth
    _, _, _, st = examples(traces, root, args.val_frac, "train")
    weight = lambda sources: np.where(np.char.find(sources.astype(str), ":web") >= 0, args.web_weight, 1.0)
    model = HistGradientBoostingClassifier(**params).fit(Xt, yt, sample_weight=weight(st))
    print(f"train pairs {len(yt)} (join {yt.mean():.2f}), validation pairs {len(yv)}")
    if len(yv):
        pv = decide(model.decision_function(Xv), rv)
        print(f"validation accuracy: rules {np.mean(rv == yv):.4f}  model {np.mean(pv == yv):.4f}")
        for name, mask in (("join", yv == 1), ("part", yv == 0)):
            print(f"  true {name}: rules {np.mean(rv[mask] == yv[mask]):.4f}  model {np.mean(pv[mask] == yv[mask]):.4f}  (n={mask.sum()})")
        for source in sorted(set(sv)):
            m = sv == source
            j, p = m & (yv == 1), m & (yv == 0)
            print(f"  {source:28s} n={m.sum():5d}  errors rules {np.sum(rv[m] != yv[m]):4d} model {np.sum(pv[m] != yv[m]):4d}"
                  f"   missed joins {np.sum(rv[j] != 1)}/{np.sum(pv[j] != 1)}  wrong joins {np.sum(rv[p] != 0)}/{np.sum(pv[p] != 0)}")
    if args.final:
        X = np.concatenate([Xt, Xv]) if len(yv) else Xt
        Y = np.concatenate([yt, yv]) if len(yv) else yt
        W = np.concatenate([weight(st), weight(sv)]) if len(yv) else weight(st)
        model = HistGradientBoostingClassifier(**params).fit(X, Y, sample_weight=W)
        print(f"refit on all {len(Y)} pairs")
    with open(args.model, "wb") as f:
        pickle.dump({"model": model, "pairs": int(len(yt) + (len(yv) if args.final else 0)), "traces": [str(p) for p in args.traces]}, f)


def oracle(args):
    global KIND
    KIND = args.kind
    root = Path(args.root)
    out = {}
    for t in load_traces(args.traces):
        labels = labels_of(t, spec_for(t["key"], root))
        out[t["key"]] = for_tool(t, [-1 if v is None else v for v in labels])
    Path(args.out).write_text(json.dumps(out), encoding="utf-8")


def check(args):
    """Counts the scores in traces (made by the built tool) that differ from the pickled model's."""
    global KIND
    KIND = args.kind
    model = pickle.load(open(args.model, "rb"))["model"]
    same = differ = 0
    for t in load_traces(args.traces):
        if not items(t):
            continue
        scores = model.decision_function(np.asarray([p["f"] for p in items(t)], dtype=np.float32))
        off = np.abs(scores - [p["score"] for p in items(t)]) > 1e-6
        same += int(np.sum(~off))
        differ += int(np.sum(off))
    print(f"{KIND}: same {same} differ {differ}")
    return 1 if differ else 0


def _float_threshold(threshold):
    """The largest float at or below threshold, so float features decide the same way in 4 bytes."""
    t = np.float32(threshold)
    if float(t) > threshold:
        t = np.nextafter(t, np.float32(-np.inf))
    return float(t)


def _float_literal(value):
    text = repr(float(np.float32(value)))
    return (text if ("." in text or "e" in text or "inf" in text) else text + ".0") + "f"


def export(args):
    saved = pickle.load(open(args.model, "rb"))
    model = saved["model"]
    names = [n.strip() for n in open(args.names, encoding="utf-8") if n.strip()]
    assert model.n_trees_per_iteration_ == 1 and model.n_features_in_ == len(names)
    splits, leaves, roots = [], [], []
    for predictor in model._predictors:
        nodes = predictor[0].nodes
        index = {}
        for k, node in enumerate(nodes):
            if node["is_leaf"]:
                index[k] = ~len(leaves)
                leaves.append(float(node["value"]))
            else:
                index[k] = len(splits)
                splits.append(None)
        for k, node in enumerate(nodes):
            if not node["is_leaf"]:
                assert not node["is_categorical"]
                splits[index[k]] = (int(node["feature_idx"]), _float_threshold(float(node["num_threshold"])), index[int(node["left"])], index[int(node["right"])])
        roots.append(index[0])
    assert len(splits) < 32767 and len(leaves) < 32767, "children are stored as 16-bit indices"
    lines = ["// Generated by scripts/table_model/train.py; do not edit by hand.",
             f"// Trained on {saved['pairs']} examples from {', '.join(Path(p).stem for p in saved['traces'])}.",
             f"// {len(roots)} trees, {len(splits)} splits, {len(leaves)} leaves; features: {', '.join(names)}.",
             "constexpr bool MODEL_TRAINED = true;",
             f"constexpr int MODEL_FEATURE_COUNT = {len(names)};",
             f"constexpr double MODEL_BASELINE = {float(model._baseline_prediction.ravel()[0])!r};",
             "// Per split: threshold (go left when the feature is at or below it), left child, right child, feature.",
             "constexpr ModelSplit MODEL_SPLITS[] = {"]
    lines += [f"    {{{_float_literal(t)}, {left}, {right}, {feature}}}," for feature, t, left, right in splits]
    lines.append("};")
    lines.append("constexpr double MODEL_LEAVES[] = {")
    lines += [f"    {value!r}," for value in leaves]
    lines.append("};")
    lines.append("constexpr short MODEL_TREES[] = {" + ", ".join(map(str, roots)) + "};")
    Path(args.out).write_text("\n".join(lines) + "\n", encoding="utf-8", newline="\n")
    print(f"{len(roots)} trees, {len(splits) + len(leaves)} nodes")


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    f = sub.add_parser("fit")
    f.add_argument("--traces", nargs="+", type=Path, required=True)
    f.add_argument("--kind", default="rows", choices=["extent", "caption", "columns", "rows"])
    f.add_argument("--model", required=True)
    f.add_argument("--root", default="data")
    f.add_argument("--val-frac", type=float, default=0.2)
    f.add_argument("--trees", type=int)
    f.add_argument("--depth", type=int)
    f.add_argument("--salt", default="", help="another validation split")
    f.add_argument("--drop", type=int, nargs="*", default=[], help="features to blank, to measure what they add")
    f.add_argument("--web-weight", type=float, default=1.0, help="weight of pairs from real web pages")
    f.add_argument("--final", action="store_true", help="refit on training and validation pairs together")
    o = sub.add_parser("oracle")
    o.add_argument("--traces", nargs="+", type=Path, required=True)
    o.add_argument("--kind", default="rows", choices=["extent", "caption", "rows"])
    o.add_argument("--root", default="data")
    o.add_argument("--out", required=True)
    e = sub.add_parser("export")
    e.add_argument("--model", required=True)
    e.add_argument("--names", required=True, help="feature names, one per line (jietuba_table_tool names)")
    e.add_argument("--out", required=True)
    c = sub.add_parser("check")
    c.add_argument("--traces", nargs="+", type=Path, required=True)
    c.add_argument("--kind", default="rows", choices=["extent", "caption", "columns", "rows"])
    c.add_argument("--model", required=True)
    args = ap.parse_args()
    return {"fit": fit, "oracle": oracle, "export": export, "check": check}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
