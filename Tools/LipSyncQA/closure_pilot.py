"""Train or apply an offline Taro closure correction with scripted supervision."""

from __future__ import annotations

import argparse
from collections import Counter
import hashlib
import math
from pathlib import Path, PurePosixPath
import re
import shutil
import sys
import tarfile
import tempfile
import unicodedata

import lipsync_qa as qa


WORK_ROOT = qa.ROOT / "Saved/AILipSync/ClosurePilot"
SOURCE = "Internal WAV / Taro closure pilot"
FLEURS_SOURCE = "Google FLEURS / Taro closure pilot"
NATIVE = "ailipsync.taro_closure.native"
JOBS = "ailipsync.taro_closure.jobs"
MODEL = "ailipsync.taro_closure.ridge"
CLOSING_CONTROLS = ["CTRL_expressions_jawOpen", *(
    "CTRL_expressions_mouthLipsTogether" + suffix for suffix in ("UL", "UR", "DL", "DR"))]
CONTROLS = CLOSING_CONTROLS + [
    "CTRL_expressions_" + name for name in (
        "jawFwd", "jawLeft", "jawRight", "mouthUpperLipRaiseL", "mouthUpperLipRaiseR",
        "mouthLowerLipDepressL", "mouthLowerLipDepressR", "mouthStretchL", "mouthStretchR",
        "mouthCornerPullL", "mouthCornerPullR", "mouthCornerUpL", "mouthCornerUpR",
        "mouthDimpleL", "mouthDimpleR", "jawChinRaiseUL", "jawChinRaiseUR", "mouthUp",
    )
]
PHONES = ("b", "p", "m")
MIN_SAMPLES = 30
MAX_SAMPLES = 50
MAX_PREVIEW_SAMPLES = 5
TEACHER = {"jaw_max": 0.0, "lip_min": 0.90, "conflict_attenuation": 0.95, "fade_frames": 2,
           "lead_s": 0.025, "max_hold_s": 0.035, "hold_phone_fraction": 0.35}
FADE = 2
RIDGE = 1e-3
FEATURES = ["bias", f"current[{len(CONTROLS)}]", "b", "p", "m", "position", "envelope"]
# Keep this salt fixed so the corpus selection and held-out split remain reproducible.
STABLE_SORT_SALT = bytes.fromhex("7461726f2d636c6f737572652d76313a")
ID = re.compile(r"[A-Za-z0-9_]{1,64}\Z")
RESERVED = re.compile(r"(?:CON|PRN|AUX|NUL|COM[0-9]|LPT[0-9])\Z", re.I)


def stable_key(value):
    return hashlib.sha256(STABLE_SORT_SALT + value.encode()).digest(), value


def text_key(text):
    return "".join(c for c in unicodedata.normalize("NFKC", text).casefold() if c.isalnum())


def read_input(manifest, wav_dir):
    rows = qa.get_json(manifest)
    if not isinstance(rows, list) or not 1 <= len(rows) <= MAX_SAMPLES:
        raise ValueError("Provide a JSON array of 1–50 WAV entries (30–50 for the trial).")
    root = wav_dir.resolve(strict=True)
    if not root.is_dir():
        raise ValueError("WAV root must be a directory.")
    seen = set()
    for entry in rows:
        if not isinstance(entry, dict) or any(not isinstance(value, str) for value in entry.values()):
            raise ValueError("Each entry must be an object with string fields.")
        sample_id, wav, text = (entry.get(key, "").strip() for key in ("id", "wav", "text"))
        if not ID.fullmatch(sample_id) or RESERVED.fullmatch(sample_id) or sample_id.casefold() in seen:
            raise ValueError(f"Invalid or duplicate sample id: {sample_id!r}")
        seen.add(sample_id.casefold())
        if not text_key(text) or len(text) > 4096:
            raise ValueError(f"{sample_id}: provide a nonempty transcript of at most 4096 characters.")
        if Path(wav).is_absolute() or Path(wav).drive or Path(wav).suffix.lower() != ".wav":
            raise ValueError(f"{sample_id}: WAV must be a .wav path relative to --wav-dir.")
        path = (root / wav).resolve()
        if not path.is_relative_to(root) or path.is_relative_to(qa.WORK.resolve()):
            raise ValueError(f"{sample_id}: WAV is outside --wav-dir or in the FLEURS benchmark workspace.")
        normalized = "".join(c for c in text if not unicodedata.category(c).startswith(("P", "Z")))
        tokens = " ".join((entry.get("tokens", "").strip() or " ".join(normalized)).split())
        yield dict(sample_id=sample_id, split="custom", transcript=text, alignment_text=tokens,
                   original_file=path.relative_to(root).as_posix(),
                   speaker=unicodedata.normalize("NFKC", entry.get("speaker", "")).strip().casefold()), path


def prepare(work, manifest, wav_dir):
    sources = sorted(read_input(manifest, wav_dir), key=lambda item: item[0]["sample_id"])
    work.mkdir(parents=True, exist_ok=False)
    samples, failures = [], {}
    for sample, path in sources:
        sample_id = sample["sample_id"]
        try:
            target = qa.bundle_dir(work, sample) / "input.wav"
            qa.normalize_wav(path, target)
            sample["audio_md5"] = qa.digest(target, "md5")
            samples.append(sample)
        except (OSError, ImportError, RuntimeError, ValueError, EOFError) as error:
            failures[sample_id] = f"WAV import: {error}"
    qa.write_json(work / "manifest.json", {
        "source": {"name": SOURCE}, "samples": samples, "import_failures": failures,
    })
    print(f"Normalized {len(samples)}/{len(sources)} local WAV files.")


def fleurs_candidates(lines, benchmark, lexicon):
    excluded_ids = {s["text_id"] for s in benchmark["samples"]}
    excluded_text = {text_key(s["transcript"]) for s in benchmark["samples"]}
    excluded_wav = {s["original_file"] for s in benchmark["samples"]}
    candidates = []
    for line in lines:
        index, wav, text, normalized, _, samples, _ = line.split("\t")
        key = text_key(text)
        length = int(samples) / qa.RATE
        if (index in excluded_ids or key in excluded_text or wav in excluded_wav or not key
                or not re.fullmatch(r"[0-9]+\.wav", wav) or not 3 <= length <= 20):
            continue
        words = normalized.split()
        if not words or not all(word in lexicon for word in words):
            continue
        phones = set.union(set(), *(lexicon[word] & qa.PHONES.keys() for word in words))
        if phones:
            candidates.append((length > 10, ("pʰ" not in phones) if length > 10 else False, stable_key(wav),
                               key, dict(sample_id="fleurs_closure_" + wav[:-4], text_id=index, split="custom",
                                         transcript=text, alignment_text=" ".join(words),
                                         original_file=wav, speaker="")))
    seen_ids, seen_text, seen_wav = set(), set(), set()
    for _, _, _, key, row in sorted(candidates, key=lambda item: item[:3]):
        if row["text_id"] not in seen_ids and key not in seen_text and row["original_file"] not in seen_wav:
            seen_ids.add(row["text_id"])
            seen_text.add(key)
            seen_wav.add(row["original_file"])
            yield row


def prepare_fleurs(work, reserve_after=None):
    archive = qa.WORK / "dev.tar.gz"
    if qa.digest(archive) != qa.ARCHIVE_SHA256:
        raise ValueError("The local FLEURS archive does not match the pinned checksum.")
    benchmark = qa.get_json(qa.WORK / "manifest.json")
    if benchmark.get("source", {}).get("revision") != qa.FLEURS_REVISION or len(benchmark["samples"]) != 24:
        raise ValueError("Cannot verify the original 24-sample FLEURS benchmark.")
    lexicon = qa.romanized_starts(qa.EXTERNAL / "mandarin_china_mfa.dict")
    candidates = list(fleurs_candidates((qa.WORK / "dev.tsv").read_text(encoding="utf-8-sig").splitlines(),
                                       benchmark, lexicon))
    if reserve_after:
        previous = pilot_manifest(reserve_after)
        summary = qa.get_json(reserve_after / "closure_summary.json")
        if previous["source"]["name"] != FLEURS_SOURCE or summary["status"] != "insufficient_data":
            raise ValueError("Reserve mode needs a completed, insufficient FLEURS run.")
        attempted = set(previous["selected_ids"])
        keep = [row for row in candidates if row["sample_id"] in summary["splits"]]
        candidates = keep + [row for row in candidates if row["sample_id"] not in attempted]
    selected = candidates[:MAX_SAMPLES]
    if not selected:
        raise ValueError("No fresh local FLEURS candidates matched the criteria.")
    work.mkdir(parents=True, exist_ok=False)
    pending = {row["original_file"]: row for row in selected}
    samples, failures = [], {}
    with tarfile.open(archive, "r|gz") as stream, tempfile.TemporaryDirectory(dir=work) as temp:
        raw = Path(temp) / "source.wav"
        for item in stream:
            name = PurePosixPath(item.name).name
            if not item.isfile() or name not in pending:
                continue
            row = pending.pop(name)
            try:
                with stream.extractfile(item) as source, raw.open("wb") as out:
                    shutil.copyfileobj(source, out)
                target = qa.bundle_dir(work, row) / "input.wav"
                qa.normalize_wav(raw, target)
                row["audio_md5"] = qa.digest(target, "md5")
                samples.append(row)
            except (OSError, ImportError, RuntimeError, ValueError, EOFError) as error:
                failures[row["sample_id"]] = f"WAV import: {error}"
    for row in pending.values():
        failures[row["sample_id"]] = "Recording missing from the pinned FLEURS archive."
    qa.write_json(work / "manifest.json", {
        "source": {**benchmark["source"], "name": FLEURS_SOURCE, "excluded_benchmark_samples": 24},
        "selected_ids": [row["sample_id"] for row in selected],
        "samples": sorted(samples, key=lambda row: row["sample_id"]), "import_failures": failures,
    })
    print(f"Normalized {len(samples)}/{len(selected)} selected FLEURS recordings; benchmark untouched.")


def pilot_manifest(work):
    manifest = qa.get_json(work / "manifest.json")
    if manifest["source"]["name"] not in (SOURCE, FLEURS_SOURCE) and not manifest.get("evaluation_only"):
        raise ValueError("Use a manifest created by closure_pilot.py prepare, not the QA benchmark.")
    return manifest


def reuse_aligned(work, source, labels=None):
    """Start a separate run with frozen WAVs, Claire curves and MFA reports, but no native outputs."""
    manifest = qa.get_json(source / "manifest.json")
    samples = manifest["samples"]
    if manifest["source"]["name"] not in (SOURCE, FLEURS_SOURCE) and labels is None:
        raise ValueError("Reuse needs an earlier closure pilot, or explicit visual review labels for evaluation.")
    if labels is not None:
        ids = {row["sample_id"] for row in samples}
        misses = [row for row in qa.get_json(labels) if row.get("label") == "miss" and row["sample_id"] in ids]
        if not misses:
            raise ValueError("No visually reviewed misses from this source batch.")
        selected = {row["sample_id"] for row in misses}
        samples = [row for row in samples if row["sample_id"] in selected]
        manifest = {**manifest, "source": {**manifest["source"], "purpose": "visual evaluation only"},
                    "evaluation_only": True, "review_events": misses, "import_failures": {}}
    if not 1 <= len(samples) <= MAX_SAMPLES:
        raise ValueError("Expected 1–50 aligned source entries.")
    work.mkdir(parents=True, exist_ok=False)
    for sample in samples:
        src, dst = qa.bundle_dir(source, sample), qa.bundle_dir(work, sample)
        dst.mkdir(parents=True)
        for name in ("input.wav", "curves.json", "review.qa.json"):
            if (src / name).is_file():
                shutil.copyfile(src / name, dst / name)
        if labels is not None and "audio_md5" not in sample:
            # The old benchmark stores the normalized WAV fingerprint in each report,
            # rather than in its preparation manifest. queue_export rechecks it against the WAV.
            sample["audio_md5"] = qa.get_json(dst / "review.qa.json")["audio_md5"]
    qa.write_json(work / "manifest.json", {**manifest, "samples": samples})
    print(f"Copied immutable alignment inputs for {len(samples)} clips into a fresh run.")


def matching_report(directory, sample):
    report = qa.get_json(directory / "review.qa.json")
    if (report.get("schema") != qa.SCHEMA or report.get("sample_id") != sample["sample_id"]
            or report.get("audio_md5") != sample["audio_md5"]
            or report.get("audio_md5") != qa.digest(directory / "input.wav", "md5")
            or report.get("curve_md5") != qa.digest(directory / "curves.json", "md5")):
        raise ValueError("QA report does not match the import or curve fingerprints.")
    if report.get("alignment_status") != "aligned":
        raise ValueError("Unaligned: " + report.get("alignment_error", "no MFA result"))
    return report


def jobs(work, mode, sample_ids):
    qa.write_json(work / f"closure_{mode}.json", {"schema": JOBS, "mode": mode, "sample_ids": sample_ids})


def queue_export(work):
    if (work / "closure_export.json").exists():
        raise ValueError("Export jobs already exist; reuse them in UE or use a fresh work folder.")
    eligible, failures = [], {}
    for sample in pilot_manifest(work)["samples"]:
        try:
            directory = qa.bundle_dir(work, sample)
            report = matching_report(directory, sample)
            if not any(assessed_event(event) for event in report["events"]):
                raise ValueError("No assessed b/p/m window.")
            eligible.append(sample["sample_id"])
        except (OSError, KeyError, ValueError, TypeError) as error:
            failures[sample["sample_id"]] = str(error)
    jobs(work, "export", eligible)
    qa.write_json(work / "closure_export_skipped.json", failures)
    if not eligible:
        qa.write_json(work / "closure_export_result.json", {"schema": JOBS, "mode": "export", "samples": {}})
    print(f"Queued {len(eligible)} clips for UE export; {len(failures)} skipped.")


def assessed_event(event):
    return event.get("status") in {"clear", "suspect"} and event.get("phone") in PHONES


def native_original(path, report):
    clip = qa.get_json(path)
    if clip.get("schema") != NATIVE:
        raise ValueError("Expected a Taro native closure snapshot. Re-export the clip in UE.")
    if (clip.get("variant") != "original" or clip.get("channels") != CONTROLS
            or any(not isinstance(clip.get(key), str) or not clip[key] for key in ("pose", "mesh"))
            or clip.get("report_md5") != qa.digest(path.with_name("review.qa.json"), "md5")
            or any(clip.get(key) != report[key] for key in ("sample_id", "audio_md5", "curve_md5"))):
        raise ValueError("Native export does not match the QA report or Taro controls.")
    fps, frames = clip["fps"], clip["frames"]
    if (type(fps) is not int or not 1 <= fps <= 120 or not 2 <= len(frames) <= 36_000
            or any(len(row) != len(CONTROLS) or any(type(x) not in (int, float) or not math.isfinite(x) for x in row)
                   for row in frames)):
        raise ValueError("Invalid native frame ranges or control values.")
    return clip


def event_windows(events, fps, count):
    for event in sorted(filter(assessed_event, events), key=lambda item: (item["window_s"], item["phone"])):
        lo, hi = event["window_s"]
        if not math.isfinite(lo) or not math.isfinite(hi) or not 0 <= lo <= hi <= 600:
            continue
        start, end = event["start_s"], event["end_s"]
        if not (lo <= start <= hi and start < end <= 600):
            continue
        lo = max(lo, start - TEACHER["lead_s"])
        hi = min(hi, start + min(TEACHER["max_hold_s"], TEACHER["hold_phone_fraction"] * (end - start)))
        first, last = math.ceil(lo * fps - 1e-8), math.floor(hi * fps + 1e-8)
        if last >= count or last < first:
            continue
        yield event, first, last


def envelope(windows, fps, count):
    """Winner per frame: greatest weight, then earliest valid window."""
    output = [None] * count
    for event, first, last in windows:
        # Reach zero at or before the next phone; don't hold the following vowel.
        stop = min(count, last + FADE + 1, math.ceil(event["end_s"] * fps - 1e-8))
        for index in range(max(0, first - FADE), stop):
            distance = max(0, first - index, index - last)
            r = 1 - distance / (FADE + 1 if index <= last else stop - last)
            weight = r*r*(3 - 2*r)
            if output[index] is None or weight > output[index][0]:
                output[index] = weight, PHONES.index(event["phone"]), (index - first) / max(1, last - first)
    return output


def synthetic_delta(frames, weights):
    lip_end = len(CLOSING_CONTROLS)
    return [
        [weight[0] * (min(row[0], TEACHER["jaw_max"]) - row[0]),
         *(weight[0] * max(TEACHER["lip_min"] - x, 0.0) for x in row[1:lip_end]),
         *(-weight[0] * TEACHER["conflict_attenuation"] * x for x in row[lip_end:])]
        if weight else [0.0] * len(row)
        for row, weight in zip(frames, weights)
    ]


def split_records(records):
    """Keep every connected audio, transcript and (when known) speaker group in one split."""
    parent = {record["sample_id"]: record["sample_id"] for record in records}

    def group(key):
        while parent[key] != key:
            parent[key] = parent[parent[key]]
            key = parent[key]
        return key

    speakers = {record["speaker"] for record in records if record["speaker"]}
    identify = {}
    for record in sorted(records, key=lambda item: item["sample_id"]):
        sample_id = record["sample_id"]
        keys = [("audio", record["audio_md5"]), ("text", text_key(record["transcript"]))]
        if len(speakers) >= 2 and record["speaker"]:
            keys.append(("speaker", record["speaker"]))
        for key in keys:
            existing = identify.setdefault(key, sample_id)
            parent[group(sample_id)] = group(existing)

    by_root = {}
    for record in records:
        by_root.setdefault(group(record["sample_id"]), []).append(record["sample_id"])
    groups = sorted((tuple(sorted(members)) for members in by_root.values()), key=lambda g: stable_key(g[0]))
    attainable = {0: ()}
    for index, members in enumerate(groups):
        for count, subset in list(attainable.items()):
            attainable.setdefault(count + len(members), (*subset, index))
    possible = [n for n in attainable if 0 < n < len(records)]
    enough_for_preview = [n for n in possible if n >= 3]
    target = len(records) * 0.2
    count = min(enough_for_preview or possible, key=lambda n: (abs(n - target), n), default=0)
    heldout = {sample_id for index in attainable[count] for sample_id in groups[index]}
    return {record["sample_id"]: "holdout" if record["sample_id"] in heldout else "train" for record in records}


def design(frames, weights):
    for index, item in enumerate(weights):
        if item is None:
            continue
        weight, phone, position = item
        yield index, [weight * x for x in (1, *frames[index], *(float(phone == j) for j in range(3)), position, weight)]


def shifted(frames, delta):
    return [[x + d if d else x for x, d in zip(row, change)]
            for row, change in zip(frames, delta)]


def predict(record, coefficients):
    frames, weights = record["frames"], record["weights"]
    result = [[0.0] * len(frames[0]) for _ in frames]
    lip_end = len(CLOSING_CONTROLS)
    for index, features in design(frames, weights):
        raw = features @ coefficients
        limit = weights[index][0]
        jaw, *lips = frames[index][:lip_end]
        result[index] = [min(0.0, max(-limit * max(jaw, 0.0), float(raw[0]))),
                         *(max(0.0, min(limit * max(1.0 - value, 0.0), float(delta)))
                           for value, delta in zip(lips, raw[1:lip_end])),
                         *(min(max(0.0, -limit * value), max(min(0.0, -limit * value), float(delta)))
                           for value, delta in zip(frames[index][lip_end:], raw[lip_end:]))]
    return shifted(frames, result)


def write_variant(record, variant, rows, split):
    clip, directory = record["clip"], record["directory"]
    qa.write_json(directory / f"native_{variant}.json", {
        **clip, "variant": variant, "label_source": "synthetic", "reference_md5": record["reference_md5"],
        "split": split, "frames": rows,
    })


def collect_records(work):
    manifest = pilot_manifest(work)
    request = qa.get_json(work / "closure_export.json")
    export = qa.get_json(work / "closure_export_result.json")
    if (request.get("schema") != JOBS or export.get("schema") != JOBS or export.get("mode") != "export"
            or set(request["sample_ids"]) != export["samples"].keys()):
        raise ValueError("UE export results do not match the queued samples.")
    skipped = {**manifest["import_failures"], **qa.get_json(work / "closure_export_skipped.json")}
    records = []
    for sample in manifest["samples"]:
        key = sample["sample_id"]
        if key in skipped:
            continue
        try:
            if "error" in export["samples"][key]:
                raise ValueError("UE export: " + export["samples"][key]["error"])
            directory = qa.bundle_dir(work, sample)
            report = matching_report(directory, sample)
            baseline = directory / "native_original.json"
            clip = native_original(baseline, report)
            frames = clip["frames"]
            windows = list(event_windows(report["events"], clip["fps"], len(frames)))
            weights = envelope(windows, clip["fps"], len(frames))
            if not any(weights):
                raise ValueError("No valid native closure frames.")
            delta = synthetic_delta(frames, weights)
            active = [i for i, row in enumerate(delta) if any(row)]
            records.append(dict(sample, directory=directory, clip=clip, frames=frames,
                                windows=windows, weights=weights,
                                delta=delta, active=active,
                                reference_md5=qa.digest(baseline, "md5")))
        except (OSError, KeyError, ValueError, TypeError) as error:
            skipped[key] = str(error)
    return manifest, records, skipped


def rig_key(record):
    return {key: record["clip"][key] for key in ("mesh", "pose", "fps")}


def load_model(path):
    import numpy as np

    model = qa.get_json(path)
    rig = model.get("rig")
    if model.get("schema") != MODEL:
        raise ValueError("Expected a Taro closure weight file.")
    if (model.get("label_source") != "synthetic"
            or model.get("channels") != CONTROLS or model.get("feature_order") != FEATURES
            or model.get("teacher") != TEACHER
            or model.get("all_features_envelope_weighted") is not True or not isinstance(rig, dict)
            or not all(isinstance(rig.get(key), str) and rig[key] for key in ("mesh", "pose"))
            or type(rig.get("fps")) is not int or not 1 <= rig["fps"] <= 120):
        raise ValueError("Invalid closure model format, controls or rig.")
    weights = np.asarray(model.get("coefficients"), dtype=np.float64)
    feature_count = len(CONTROLS) + len(FEATURES) - 1
    if weights.shape != (feature_count, len(CONTROLS)) or not np.isfinite(weights).all():
        raise ValueError("Invalid closure model coefficients.")
    return rig, weights


def checked_prediction(record, coefficients):
    predicted = predict(record, coefficients)
    if any(not mask and old != new for mask, old, new in
           zip(record["weights"], record["frames"], predicted)):
        raise ValueError("Prediction changed native curves outside the closure envelope.")
    return predicted


def comparison_frames(records, review_events=()):
    """Choose onset frames by visible miss labels if present, or by competing baseline controls."""
    reviews = {(item["sample_id"], item["event_id"]): item for item in review_events}
    candidates = []
    for record in records:
        key = record["sample_id"]
        fps = record["clip"]["fps"]
        for event, first, last in record["windows"]:
            onset = event["start_s"]
            review = reviews.get((key, event.get("event_id")))
            if review_events and (review is None or review["word"] != event.get("word")
                                  or abs(review["start_s"] - onset) > 1e-6):
                continue
            closure = max(first, min(last, round(onset * fps)))
            earliest = max(last + 1, round((event["end_s"] + 0.055) * fps))
            release = next((i for i in range(earliest, min(len(record["weights"]), earliest + math.ceil(0.12 * fps)))
                            if record["weights"][i] is None), None)
            row = record["clip"]["frames"][closure]
            conflicts = sorted(map(abs, row[len(CLOSING_CONTROLS):]), reverse=True)
            score = max(row[0], 0.0) + sum(conflicts[:3]) / 3
            if review or any(record["delta"][closure]):
                candidates.append(dict(sample_id=key, event_id=event.get("event_id"), phone=event["phone"],
                                       word=event.get("word", ""), fps=fps, closure=closure, release=release,
                                       baseline_conflict_proxy=score, visually_reviewed_miss=bool(review)))
    candidates.sort(key=lambda row: (-row["baseline_conflict_proxy"], stable_key(row["sample_id"]), row["closure"]))
    selected, used = [], set()
    # Rarest phone first; a single clip cannot take multiple preview slots.
    coverage = Counter(row["phone"] for row in candidates)
    for phone in sorted(PHONES, key=lambda name: coverage[name]):
        match = next((row for row in candidates if row["phone"] == phone and row["sample_id"] not in used), None)
        if match:
            selected.append(match)
            used.add(match["sample_id"])
    for row in candidates:
        if len(selected) >= MAX_PREVIEW_SAMPLES:
            break
        if row["sample_id"] not in used:
            selected.append(row)
            used.add(row["sample_id"])
    return sorted(selected, key=lambda row: PHONES.index(row["phone"]))


def core_metrics(baseline, target, predicted):
    import numpy as np

    rows = np.asarray(baseline), np.asarray(target), np.asarray(predicted)
    lip_end = len(CLOSING_CONTROLS)
    groups = {"jaw": slice(0, 1), "lip_together": slice(1, lip_end), "opposing_controls": slice(lip_end, None)}
    return {"frames": len(baseline), **{
        name: dict(zip(("original_abs_mean", "script_abs_mean", "model_abs_mean"),
                       [float(np.abs(values[:, columns]).mean()) for values in rows]))
        for name, columns in groups.items()
    }}


def fit(work):
    if (work / "closure_summary.json").exists():
        raise ValueError("This work folder already has a final report. Use a fresh run folder.")
    manifest = pilot_manifest(work)
    if manifest.get("evaluation_only"):
        raise ValueError("Visually reviewed evaluation clips are excluded from fitting.")
    _, records, skipped = collect_records(work)
    assignment = split_records(records)
    counts, modified = Counter(assignment.values()), Counter()
    phones = {partition: dict.fromkeys(PHONES, 0) for partition in ("train", "holdout")}
    for record in records:
        split = assignment[record["sample_id"]]
        write_variant(record, "script", shifted(record["clip"]["frames"], record["delta"]), split)
        write_variant(record, "delta", record["delta"], split)
        modified[split] += len(record["active"])
        for event, _, _ in record["windows"]:
            phones[split][event["phone"]] += 1
    summary = {
        "label_source": "synthetic", "scope": "Script imitation only; not mouth closure quality.",
        "teacher": TEACHER,
        "valid_samples": len(records), "split_counts": dict(counts), "modified_frames": dict(modified),
        "splits": assignment, "skipped": skipped, "phone_events": phones, "source": manifest["source"],
    }
    if len(records) < MIN_SAMPLES or not modified["train"] or not modified["holdout"]:
        summary["status"] = "insufficient_data"
        summary["reason"] = "Need at least 30 valid clips and modified frames in both leakage-free splits."
        qa.write_json(work / "closure_summary.json", summary)
        print(summary["reason"] + " Wrote the synthetic pairs and report only.")
        return

    import numpy as np

    rig = rig_key(records[0])
    if any(rig_key(record) != rig for record in records):
        raise ValueError("Training clips have mixed rig identities or frame rates.")

    x, y, example_phones = [], [], []
    holdout = []
    for record in records:
        if assignment[record["sample_id"]] == "train":
            for index, features in design(record["frames"], record["weights"]):
                x.append(features)
                y.append(record["delta"][index])
                example_phones.append(record["weights"][index][1])
        else:
            holdout.append(record)
    x, y = np.asarray(x, dtype=np.float64), np.asarray(y, dtype=np.float64)
    frame_counts = Counter(example_phones)
    # Give under-represented phones a little more say without letting a few clips dominate.
    fit_weights = {i: min(3.0, max(frame_counts.values()) / n) for i, n in frame_counts.items()}
    w = np.sqrt([fit_weights[i] for i in example_phones])[:, None]
    x, y = x * w, y * w
    coefficients = np.linalg.solve(x.T @ x + RIDGE * np.eye(x.shape[1]), x.T @ y)
    qa.write_json(work / "closure_model.json", {
        "schema": MODEL, "label_source": "synthetic", "channels": CONTROLS, "ridge": RIDGE,
        "feature_order": FEATURES, "rig": rig, "source": manifest["source"],
        "teacher": summary["teacher"], "split_assignments": assignment,
        "phone_fit_weights": {PHONES[i]: w for i, w in sorted(fit_weights.items())},
        "all_features_envelope_weighted": True, "coefficients": coefficients.tolist(),
    })
    changed_rows = []
    core_original, core_script, core_model = [], [], []
    holdout_frames = 0
    for record in holdout:
        frames = record["frames"]
        output = checked_prediction(record, coefficients)
        holdout_frames += len(frames)
        write_variant(record, "model", output, "holdout")
        for i, weight in enumerate(record["weights"]):
            if weight and weight[0] == 1.0:
                core_original.append(frames[i])
                core_script.append([x + d for x, d in zip(frames[i], record["delta"][i])])
                core_model.append(output[i])
        for i in record["active"]:
            changed_rows.extend((abs((x - p) + target), abs(target)) for x, p, target in
                                zip(frames[i], output[i], record["delta"][i]))
    examples = comparison_frames(holdout)
    preview_ids = [e["sample_id"] for e in examples]
    jobs(work, "preview", preview_ids)
    errors = np.asarray(changed_rows)
    model_mae, no_edit_mae = errors.mean(axis=0).tolist()
    summary.update(status="trial_complete", holdout_active_scalar_count=len(changed_rows),
                   holdout_active_mae_model=model_mae, holdout_active_mae_no_edit=no_edit_mae,
                   holdout_total_frames=holdout_frames,
                   holdout_core_controls=core_metrics(core_original, core_script, core_model),
                   beats_no_edit=model_mae < no_edit_mae, preview_samples=preview_ids,
                   preview_shortfall=MAX_PREVIEW_SAMPLES - len(preview_ids), outside_window_exact=True,
                   comparison_frames=examples)
    qa.write_json(work / "closure_summary.json", summary)
    print(f"Trial finished: {len(records)} clips; see closure_summary.json (synthetic labels).")


def apply_model(work, path, verify_holdout=False):
    rig, coefficients = load_model(path)
    manifest, records, skipped = collect_records(work)
    if verify_holdout:
        split = qa.get_json(work / "closure_summary.json")["splits"]
        holdout = {key for key, group in split.items() if group == "holdout"}
        checked, largest = set(), 0.0
        for record in records:
            key = record["sample_id"]
            if key in holdout:
                if rig_key(record) != rig:
                    raise ValueError("Model rig does not match the holdout clip.")
                current = checked_prediction(record, coefficients)
                expected = qa.get_json(record["directory"] / "native_model.json")["frames"]
                if (len(current) != len(expected) or any(len(row) != len(current[0]) for row in expected)):
                    raise ValueError("Saved holdout predictions are incomplete.")
                largest = max(largest, max(abs(x - y) for a, b in zip(current, expected) for x, y in zip(a, b)))
                checked.add(key)
        if not holdout or checked != holdout or largest > 1e-9:
            raise ValueError("The reloaded model did not reproduce all holdout predictions.")
        print(f"Reloaded weights reproduced {len(checked)} holdout clips (max abs difference {largest:.3g}).")
        return

    if any((work / name).exists() for name in ("closure_summary.json", "closure_preview.json",
                                              "closure_apply_summary.json")):
        raise ValueError("Use a fresh exported work folder to apply a saved model.")
    compatible = []
    for record in records:
        key = record["sample_id"]
        if rig_key(record) != rig:
            skipped[key] = "Model rig / frame rate mismatch; no correction applied."
            continue
        write_variant(record, "model", checked_prediction(record, coefficients), "apply")
        write_variant(record, "script", shifted(record["clip"]["frames"], record["delta"]), "apply")
        compatible.append(record)
    examples = comparison_frames(compatible, manifest.get("review_events", ()))
    preview = [e["sample_id"] for e in examples]
    if preview:
        jobs(work, "preview", preview)
    qa.write_json(work / "closure_apply_summary.json", {
        "status": "applied", "model_sha256": qa.digest(path), "preview_samples": preview,
        "preview_shortfall": MAX_PREVIEW_SAMPLES - len(preview),
        "comparison_frames": examples, "skipped": skipped,
        "applied": len(compatible), "label_source": "synthetic",
    })
    print(f"Applied saved model to {len(compatible)} aligned clips; {len(skipped)} skipped.")


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    commands = cli.add_subparsers(dest="command", required=True)
    for mode in ("prepare", "prepare-fleurs", "reuse-aligned", "export-jobs", "fit", "apply-model"):
        command = commands.add_parser(mode)
        command.add_argument("--work", type=Path, required=True)
        if mode == "prepare":
            command.add_argument("--manifest", type=Path, required=True)
            command.add_argument("--wav-dir", type=Path, required=True)
        if mode == "prepare-fleurs":
            command.add_argument("--reserve-after", type=Path)
        if mode == "reuse-aligned":
            command.add_argument("--from-work", type=Path, required=True)
            command.add_argument("--review-labels", type=Path)
        if mode == "apply-model":
            command.add_argument("--model", type=Path, required=True)
            command.add_argument("--verify-holdout", action="store_true")
    args = cli.parse_args()
    work = args.work.resolve()
    if work == WORK_ROOT.resolve() or not work.is_relative_to(WORK_ROOT.resolve()):
        cli.error("--work must be a run folder under Saved/AILipSync/ClosurePilot.")
    try:
        if args.command == "prepare":
            prepare(work, args.manifest, args.wav_dir)
        elif args.command == "prepare-fleurs":
            prepare_fleurs(work, args.reserve_after)
        elif args.command == "reuse-aligned":
            reuse_aligned(work, args.from_work.resolve(), args.review_labels)
        elif args.command == "export-jobs":
            queue_export(work)
        elif args.command == "apply-model":
            apply_model(work, args.model, args.verify_holdout)
        else:
            fit(work)
        return 0
    except (OSError, KeyError, ImportError, ValueError, TypeError) as error:
        print(f"Closure pilot: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
