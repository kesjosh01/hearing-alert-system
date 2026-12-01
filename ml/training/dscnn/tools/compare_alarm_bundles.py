"""Compare actual int8 alerts on paired playbacks before changing the S3 default."""
import argparse
import json
from pathlib import Path

from train_siren_overfit import (EXPANDED, PREVIOUS_DEFAULT, LogMel, classify, digest,
                                 dump, frames, load_int8, pcm, presence, read_data)


def summarize(rows, model):
    def count(kind, outcome=None):
        return sum(row["kind"] == kind and (outcome is None or row[model] == outcome) for row in rows)

    results = {outcome: count("alarm_original", outcome) for outcome in ("fire", "bell", "both", "none")}
    results["bell_only"] = count("bell_original", "bell")
    results["controls_false"] = count("other_control") - count("other_control", "none")
    results["fit_other_false"] = count("other_fit") - count("other_fit", "none")
    results["control_fire_false"] = sum(row["kind"] == "other_control" and row[model] in ("fire","both") for row in rows)
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("dataset", "legacy", "candidate", "report"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    models = {"previous": PREVIOUS_DEFAULT, "candidate": args.candidate}
    binaries = {k: p / "esp32s3/model_int8.tflite" for k, p in models.items()}
    runtime = {k: load_int8(p) for k, p in binaries.items()}
    front = LogMel()
    rows = []

    def playback(kind, name, signal):
        features = [front(chunk) for chunk in frames(signal)]
        row = {"kind": kind, "id": name, "windows": len(features)}
        for model, interp in runtime.items():
            hit = presence(classify(interp, features)).any(axis=0)
            row[model] = ("none", "fire", "bell", "both")[int(hit[0]) + 2*int(hit[1])]
        rows.append(row)

    review = json.loads((args.dataset / "data" / EXPANDED / "intervals.json").read_text())
    source_hashes = {r["raw_path"]: r["raw_sha256"] for r in review}
    for raw, expected in sorted(source_hashes.items()):
        path = args.dataset / raw
        if digest(path) != expected:
            raise ValueError(f"Alarm source changed: {path.name}")
        playback("alarm_original", path.stem[-2:], pcm(path))
    # Check that an alarm is actually learned inside an annotated interval in
    # each source. Exact short fragments cannot always span two microphone hops.
    for rec, excerpt, whole in read_data(args.dataset, args.legacy, EXPANDED):
        if rec["role"] == "cycle":
            continue
        if rec["label"] == "fire_alarm":
            playback("alarm_interval", rec["id"], excerpt)
        elif rec["label"] == "doorbell":
            playback("bell_original", rec["id"], whole)
        else:
            kind = "other_control" if rec["role"] == "control" else "other_fit"
            playback(kind, rec["id"], excerpt)
    counts = {kind: sum(r["kind"] == kind for r in rows) for kind in {r["kind"] for r in rows}}
    if counts != {"alarm_original":17,"alarm_interval":27,"bell_original":27,"other_control":2,"other_fit":7}:
        raise ValueError(f"Comparison inventory changed: {counts}")
    # Verify the baseline playback convention against the previous release.
    baseline_rows = json.loads((PREVIOUS_DEFAULT / "folder_playback.json").read_text())
    historical = {r["source"]: "+".join(r["new"]) for r in baseline_rows}
    actual = {r["id"]: {"none":"","both":"fire+bell"}.get(r["previous"], r["previous"])
              for r in rows if r["kind"] == "alarm_original"}
    if historical != actual:
        raise ValueError("Previous firmware model playback differs from the recorded release")
    previous, candidate = (summarize(rows, model) for model in models)
    fitted = {r["id"][5:7] for r in rows if r["kind"] == "alarm_interval" and r["candidate"] == "fire"}
    previous_targets_preserved = all(r["candidate"] == "fire" for r in rows
        if r["kind"] == "alarm_original" and r["id"] in ("08","10","13"))
    criteria = dict(more_fire_only=candidate["fire"] > previous["fire"],
                    retains_previous_target_alarms=previous_targets_preserved,
                    doorbell_retained=candidate["bell_only"] >= previous["bell_only"],
                    no_extra_fit_other_false=candidate["fit_other_false"] <= previous["fit_other_false"],
                    no_extra_control_false=candidate["controls_false"] <= previous["controls_false"],
                    no_extra_control_fire=candidate["control_fire_false"] <= previous["control_fire_false"])
    report = dict(previous_bundle=PREVIOUS_DEFAULT.name,candidate_bundle=EXPANDED,
                  tflite_sha256={k:digest(p) for k,p in binaries.items()},
                  denominators=counts, previous=previous, candidate=candidate,
                  sources_with_correct_annotated_interval=sorted(fitted), criteria=criteria,
                  promote=all(criteria.values()), files=rows)
    dump(args.report, report)
    print(json.dumps({k:v for k,v in report.items() if k!="files"},indent=2))


if __name__ == "__main__":
    main()
