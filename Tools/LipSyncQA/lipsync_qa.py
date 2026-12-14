"""Build and evaluate offline Mandarin lip-sync QA bundles (Windows/UE 5.5)."""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unicodedata
import urllib.request
import wave
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "Saved/AILipSync/QA"
EXTERNAL = ROOT / "ThirdParty/LipSyncQA"
FLEURS_REVISION = "d7c758a6dceecd54a98cac43404d3d576e721f07"
FLEURS_URL = f"https://huggingface.co/datasets/google/fleurs/resolve/{FLEURS_REVISION}/data/cmn_hans_cn"
ARCHIVE_SHA256 = "3bc33212d5974eef7feb04bc4792458d6cd7e14ff10a1a24772f3c45ea87a822"
PHONES = {"p": "b", "pʰ": "p", "m": "m"}
DEFAULT = {"jaw_min": 0.18, "close_max": 0.12}
SCHEMA = "ailipsync.qa.v1"
RATE = 16000


def get_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def write_json(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_text(json.dumps(data, ensure_ascii=False, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    temporary.replace(path)


def digest(path, algorithm="sha256"):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, algorithm).hexdigest()


def download(url, target):
    if target.is_file():
        return
    target.parent.mkdir(parents=True, exist_ok=True)
    temporary = target.with_suffix(target.suffix + ".part")
    with urllib.request.urlopen(url, timeout=90) as response, temporary.open("wb") as stream:
        shutil.copyfileobj(response, stream)
    temporary.replace(target)


def romanized_starts(dictionary):
    """Index lexicon tokens by possible bilabial onsets, not by Unicode character."""
    result = {}
    for row in dictionary.read_text(encoding="utf-8-sig").splitlines():
        parts = row.split("\t")
        if len(parts) < 2 or not parts[-1].split():
            continue
        result.setdefault(parts[0], set()).add(parts[-1].split()[0])
    return result


def normalize_wav(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    if source.resolve() == target.resolve():
        raise ValueError("WAV input must not be the bundle's output file.")
    try:
        with wave.open(str(source), "rb") as stream:
            samples = stream.getnframes()
            pcm16 = (stream.getframerate(), stream.getnchannels(), stream.getsampwidth()) == (RATE, 1, 2)
            pcm = stream.readframes(samples) if pcm16 else None
    except wave.Error:
        pcm16 = False
    if pcm16:
        if not 544 <= samples <= RATE * 600 or len(pcm) != samples * 2:
            raise ValueError(f"Invalid PCM length: {source.name}")
        with wave.open(str(target), "wb") as stream:
            stream.setparams((1, 2, RATE, 0, "NONE", "not compressed"))
            stream.writeframes(pcm)
        return

    # Only non-standard WAV needs these optional libraries (installed with the MFA environment).
    import soundfile as sf
    from scipy.signal import resample_poly

    with sf.SoundFile(source) as stream:
        source_rate = stream.samplerate
        if not 0.034 <= len(stream) / source_rate <= 600 or not 1 <= stream.channels <= 2:
            raise ValueError(f"Expected 34 ms–600 s mono/stereo audio: {source.name}")
        samples = stream.read(always_2d=True, dtype="float32").mean(axis=1)
    if source_rate != RATE:
        divisor = math.gcd(source_rate, RATE)
        samples = resample_poly(samples, RATE // divisor, source_rate // divisor)
    sf.write(target, samples, RATE, subtype="PCM_16")


def prepare(args):
    table = args.work / "dev.tsv"
    archive = args.work / "dev.tar.gz"
    download(FLEURS_URL + "/dev.tsv", table)
    if not args.archive:
        download(FLEURS_URL + "/audio/dev.tar.gz", archive)
    else:
        archive = args.archive
    if digest(archive) != ARCHIVE_SHA256:
        raise ValueError("FLEURS dev archive does not match the pinned SHA-256.")
    lexicon = romanized_starts(args.dictionary)
    pool = []
    for line in table.read_text(encoding="utf-8-sig").splitlines():
        index, wav, transcript, normalized, _, samples, _ = line.split("\t")
        words = normalized.split()
        onsets = set.union(set(), *(lexicon.get(word, set()) & PHONES.keys() for word in words))
        if (wav.endswith(".wav") and wav[:-4].isdigit() and 3 <= int(samples) / RATE <= 10
                and all(word in lexicon for word in words) and onsets):
            pool.append((index, wav, transcript, normalized, onsets))
    pool.sort(key=lambda item: hashlib.sha256(("ailipsync-qa-v1:" + item[1]).encode()).digest())
    chosen = []
    seen = set()
    for split, count in (("calibration", 8), ("holdout", 16)):
        # Rotate which pair of sounds is required so neither subset omits a target phone.
        for slot in range(count):
            required = ({"p", "m"}, {"pʰ", "m"}, {"p", "pʰ"})[slot % 3]
            found = next((item for item in pool if item[0] not in seen and required <= item[4]), None)
            if not found:
                found = next((item for item in pool if item[0] not in seen and
                              ("p", "pʰ", "m")[slot % 3] in item[4]), None)
            if not found:
                raise ValueError(f"Insufficient distinct FLEURS sentences for {split} slot {slot}.")
            seen.add(found[0])
            chosen.append((split, *found[:4]))
    members = {name: f"fleurs_{Path(name).stem}" for _, _, name, _, _ in chosen}
    with tarfile.open(archive, "r:gz") as files, tempfile.TemporaryDirectory(dir=args.work) as scratch:
        raw = Path(scratch) / "source.wav"
        processed = set()
        for member in files:
            name = Path(member.name).name
            if not member.isfile() or name not in members:
                continue
            with files.extractfile(member) as audio, raw.open("wb") as output:
                shutil.copyfileobj(audio, output)
            normalize_wav(raw, args.work / "bundles" / members[name] / "input.wav")
            processed.add(name)
        if processed != members.keys():
            raise ValueError(f"Missing FLEURS recordings: {sorted(members.keys() - processed)}")
    dataset = {
        "name": "Google FLEURS", "config": "cmn_hans_cn", "source_split": "dev",
        "url": "https://huggingface.co/datasets/google/fleurs", "revision": FLEURS_REVISION,
        "license": "CC BY 4.0", "archive_sha256": ARCHIVE_SHA256,
        "changes": "Subset selection and PCM16 conversion",
        "citation": "Conneau et al., FLEURS: Few-shot Learning Evaluation of Universal Representations of Speech (2022)",
    }
    manifest = {
        "source": dataset,
        "samples": [{"sample_id": members[name], "split": split, "text_id": index, "original_file": name,
                     "transcript": transcript, "alignment_text": normalized}
                    for split, index, name, transcript, normalized in chosen],
    }
    write_json(args.work / "manifest.json", manifest)
    print(f"Prepared {len(chosen)} recordings: {args.work / 'manifest.json'}")


def add(args):
    if args.work.joinpath("manifest.json").exists():
        raise ValueError("Use a fresh --work directory for a custom sample.")
    text = args.text.strip()
    normalized = "".join(c for c in text if not unicodedata.category(c).startswith(("P", "Z")))
    tokens = " ".join((args.tokens or " ".join(normalized)).split())
    if not text or not tokens or len(text) > 4096:
        raise ValueError("Provide a nonempty transcript (up to 4096 characters).")
    bundle = args.work / "bundles" / "custom"
    normalize_wav(args.wav, bundle / "input.wav")
    write_json(args.work / "manifest.json", {"source": {"name": "User-provided"},
               "samples": [{"sample_id": "custom", "split": "custom", "transcript": text,
                            "alignment_text": tokens}]})


def fixture(args):
    if args.work.joinpath("manifest.json").exists():
        raise ValueError("Use a fresh --work directory for the synthetic fixture.")
    channel_table = ROOT / "Plugins/AILipSyncPlugin/Source/AILipSyncEditor/Public/AILipSyncARKitChannels.inl"
    channels = re.findall(r'AILIPSYNC_CHANNEL\("([A-Za-z]+)"\)', channel_table.read_text(encoding="utf-8"))
    if len(set(channels)) != 52:
        raise ValueError("Invalid shared ARKit channel table.")
    samples = [
        {"sample_id": key, "split": "synthetic", "transcript": "手工构造的闭唇流程夹具，不是中文配音或模型结果"}
        for key in ("fixture_before", "fixture_after")
    ]
    source = {"name": "Hand-authored, silent integration fixture; not a measured model result"}
    for sample in samples:
        directory = bundle_dir(args.work, sample)
        directory.mkdir(parents=True, exist_ok=True)
        audio, curves = directory / "input.wav", directory / "curves.json"
        with wave.open(str(audio), "wb") as wav:
            wav.setparams((1, 2, RATE, 0, "NONE", "not compressed"))
            wav.writeframes(bytes(RATE * 2))
        frames = []
        for index in range(60):
            jaw = 0.65 * min(1, index / 12, (59 - index) / 12)
            if sample["sample_id"] == "fixture_after" and 26 <= index <= 32:
                jaw = 0.04
            frames.append([round(jaw, 6) if name == "jawOpen" else 0 for name in channels])
        write_json(curves, dict(schema="ailipsync.arkit52.v1", fps=60, channels=channels, frames=frames))
        write_json(directory / "alignment.json", dict(schema=SCHEMA, **sample, source=source, config={"synthetic": True},
                   audio_md5=digest(audio, "md5"), curve_md5=digest(curves, "md5"), alignment_status="aligned",
                   phones=[dict(phone="m", mfa_phone="m", word="妈", start_s=0.5, end_s=0.58)]))
    write_json(args.work / "manifest.json", {"source": source, "samples": samples})
    score(args)


def read_mfa(path):
    data = get_json(path)
    phone_rows, words = [], []
    for name, tier in data.get("tiers", {}).items():
        suffix = name.casefold().rsplit(" - ", 1)[-1]
        rows = tier["entries"]
        if suffix == "phones":
            phone_rows.extend(rows)
        if suffix == "words":
            words.extend(rows)
    if not phone_rows or not words:
        raise ValueError("MFA returned no phone or word intervals.")
    if any(str(word).casefold() in {"<unk>", "spn", "[unk]"} for _, _, word in words):
        raise ValueError("MFA returned an unknown word.")
    phones = []
    # Respect the aligner's pronunciation (e.g. some Mandarin characters are polyphonic).
    for start, end, label in sorted(phone_rows):
        if label not in PHONES:
            continue
        if not math.isfinite(start) or not math.isfinite(end) or not 0 <= start < end <= 600:
            raise ValueError("MFA returned an invalid time interval.")
        middle = (start + end) / 2
        word = next((word for lo, hi, word in words if lo <= middle <= hi), "")
        phones.append({"phone": PHONES[label], "mfa_phone": label, "start_s": start, "end_s": end, "word": word})
    return phones


def detect(clip, phones, settings):
    if clip.get("schema") != "ailipsync.arkit52.v1":
        raise ValueError("Expected a v1 ARKit curve clip.")
    frames, fps = clip["frames"], clip["fps"]
    if not isinstance(fps, int) or not 1 <= fps <= 120 or not 2 <= len(frames) <= 36_000:
        raise ValueError("Unsupported curve duration or frame rate.")
    jaw_i, close_i = (clip["channels"].index(name) for name in ("jawOpen", "mouthClose"))
    events = []
    for index, phone in enumerate(phones, 1):
        begin, end = phone["start_s"], phone["end_s"]
        lo, hi = max(0, begin - 0.040), (begin + end) / 2
        first, last = math.ceil(lo * fps - 1e-8), math.floor(hi * fps + 1e-8)
        event = dict(phone, event_id=f"phone_{index:03d}", window_s=[lo, hi], anchor_s=begin)
        minimum = max(2, math.ceil(0.045 * fps))
        if not phone["word"] or last >= len(frames) or last - first + 1 < minimum:
            event.update(status="unassessed", reason="unmapped_or_insufficient_window")
        else:
            indices = range(first, last + 1)
            values = [(i, frames[i][jaw_i], frames[i][close_i]) for i in indices]
            if any(not 0 <= x <= 1 or not 0 <= y <= 1 for _, x, y in values):
                raise ValueError("Closure channels contain an invalid value.")
            # A strong closure anywhere in the window overrides an earlier open approach.
            suspect = all(x >= settings["jaw_min"] and y <= settings["close_max"] for _, x, y in values)
            event.update(status="suspect" if suspect else "clear",
                         reason="sustained_open_jaw_low_mouth_close" if suspect else "no_sustained_gap",
                         jaw_min_observed=min(x for _, x, _ in values), close_max_observed=max(y for _, _, y in values))
            if suspect:
                event["anchor_s"] = ((first + last) // 2) / fps
        events.append(event)
    return events


def ensure_settings(settings):
    keys = ("jaw_min", "close_max")
    if any(not isinstance(settings.get(key), (int, float)) or not 0 < settings[key] < 1 for key in keys):
        raise ValueError("Expected jaw_min and close_max strictly between 0 and 1.")
    return {key: settings[key] for key in keys}


def run_checked(args, *, env=None, log=None):
    if log is None:
        result = subprocess.run([str(arg) for arg in args], env=env, check=False)
    else:
        with log.open("wb") as stream:
            result = subprocess.run([str(arg) for arg in args], env=env, stdout=stream,
                                    stderr=subprocess.STDOUT, check=False)
    return result.returncode


def reusable_curves(directory, audio_md5, config):
    try:
        previous = get_json(directory / "alignment.json")
        inference = ("model_config_sha256", "model_engine_sha256", "runner_sha256", "inference_parameters")
        return (previous["audio_md5"] == audio_md5
                and all(config[key] == previous["config"][key] for key in inference)
                and previous["curve_md5"] == digest(directory / "curves.json", "md5"))
    except (OSError, ValueError, KeyError):
        return False


def bundle_dir(work, sample):
    key = sample["sample_id"]
    if not key or not key.isascii() or not key.replace("_", "").isalnum():
        raise ValueError(f"Invalid sample ID: {key!r}")
    return work / "bundles" / key


def run(args):
    manifest = get_json(args.work / "manifest.json")
    mfa = shutil.which(args.mfa)
    if not mfa:
        raise ValueError("MFA was not found. Activate the aligner environment or pass --mfa.")
    lexicon = romanized_starts(args.dictionary)
    env = os.environ.copy()
    dirs = args.runtime_dir or [ROOT / "ThirdParty/CUDA-12.9/bin", ROOT / "ThirdParty/TensorRT-10.13.3.9/lib"]
    env["PATH"] = os.pathsep.join([*(str(path.resolve()) for path in dirs), env.get("PATH", "")])
    model_info = get_json(args.model)
    config = {"model": "NVIDIA Audio2Face-3D Claire v2.3.1", "model_config_sha256": digest(args.model),
              "model_engine_sha256": digest(args.model.parent / model_info["networkPath"]),
              "runner_sha256": digest(args.runner), "inference_parameters": "CLI defaults",
              "aligner": "Montreal Forced Aligner", "acoustic_sha256": digest(args.acoustic),
              "dictionary_sha256": digest(args.dictionary)}
    version = subprocess.run([mfa, "version"], capture_output=True, check=True, text=True, encoding="utf-8")
    config["aligner_version"] = version.stdout.strip()
    failures = 0
    alignment_exit = 0
    with tempfile.TemporaryDirectory(prefix="align_", dir=args.work) as folder:
        stage = Path(folder)
        corpus = stage / "corpus"
        corpus.mkdir()
        oov = {}
        for sample in manifest["samples"]:
            key = sample["sample_id"]
            unknown = sorted(set(sample["alignment_text"].split()) - lexicon.keys())
            bundle = bundle_dir(args.work, sample)
            if unknown:
                oov[key] = f"Out of vocabulary: {' '.join(unknown)}"
            else:
                shutil.copyfile(bundle / "input.wav", corpus / (key + ".wav"))
                (corpus / (key + ".lab")).write_text(sample["alignment_text"] + "\n", encoding="utf-8")
        aligned = stage / "aligned"
        align_log = args.work / "alignment.log"
        if any(corpus.glob("*.lab")):
            alignment_exit = run_checked(
                [mfa, "align", corpus, args.dictionary.resolve(), args.acoustic.resolve(), aligned,
                 "--output_format", "json", "--clean", "--num_jobs", "4", "--single_speaker",
                 "--no_tokenization", "--ignore_oovs",
                 "--temporary_directory", stage / "cache"], log=align_log)
            if alignment_exit:
                print(f"MFA failed (exit {alignment_exit}); see {align_log}. Missing alignments will be unassessed.",
                      file=sys.stderr)
        outputs = {path.stem: path for path in aligned.rglob("*.json")}
        for sample in manifest["samples"]:
            key = sample["sample_id"]
            bundle = bundle_dir(args.work, sample)
            # An incomplete rerun must not leave a seemingly valid old report.
            (bundle / "review.qa.json").unlink(missing_ok=True)
            normalized = bundle / "input.wav"
            curves = bundle / "curves.json"
            audio_md5 = digest(normalized, "md5")
            if not args.reuse_curves or not reusable_curves(bundle, audio_md5, config):
                temp_curves = curves.with_suffix(".tmp")
                temp_curves.unlink(missing_ok=True)
                log = bundle / "claire.log"
                rc = run_checked([args.runner.resolve(), "--input", normalized.resolve(), "--output",
                                  temp_curves.resolve(), "--model", args.model.resolve()], env=env, log=log)
                if rc or not temp_curves.is_file():
                    failures += 1
                    (bundle / "alignment.json").unlink(missing_ok=True)
                    print(f"Claire failed for {key} (exit {rc}); see {log}", file=sys.stderr)
                    continue
                temp_curves.replace(curves)
            report = {"schema": SCHEMA, **sample, "source": manifest["source"],
                      "audio_md5": audio_md5, "curve_md5": digest(curves, "md5"), "config": config}
            try:
                if key in oov or key not in outputs:
                    raise ValueError(oov.get(key, "MFA did not return this utterance."))
                phones = read_mfa(outputs[key])
                report.update(alignment_status="aligned", phones=phones)
            except (OSError, TypeError, KeyError, ValueError) as exc:
                report.update(alignment_status="unassessed", alignment_error=str(exc), phones=[])
            write_json(bundle / "alignment.json", report)
            print(f"{key}: {report['alignment_status']}, {len(report['phones'])} target phones")
    score(args)
    return 1 if failures or alignment_exit else 0


def records(work):
    for sample in get_json(work / "manifest.json")["samples"]:
        directory = bundle_dir(work, sample)
        if (directory / "alignment.json").is_file():
            yield directory, get_json(directory / "alignment.json"), get_json(directory / "curves.json")


def score(args):
    settings = ensure_settings(get_json(args.settings) if args.settings else DEFAULT)
    checklist = []
    count = 0
    for directory, alignment, clip in records(args.work):
        if (digest(directory / "input.wav", "md5") != alignment["audio_md5"]
                or digest(directory / "curves.json", "md5") != alignment["curve_md5"]):
            raise ValueError(f"Inputs changed for {alignment['sample_id']}; rerun the inference job.")
        report = {key: value for key, value in alignment.items() if key != "phones"}
        events = detect(clip, alignment["phones"], settings)
        write_json(directory / "review.qa.json", dict(report, settings=settings, events=events))
        checklist.extend(dict(sample_id=alignment["sample_id"], split=alignment["split"],
                              transcript=alignment["transcript"], label=None,
                              **{key: event[key] for key in ("event_id", "phone", "word", "start_s", "end_s", "window_s")})
                         for event in events)
        count += 1
    write_json(args.work / "checklist.json", checklist)
    print(f"Wrote {count} QA bundles and {len(checklist)} blind-review events.")


def manual_labels(path):
    if not path:
        return {}
    labels = {}
    for item in get_json(path):
        label = item.get("label")
        key = (item["sample_id"], item["event_id"])
        if label is None:
            continue
        if label not in {"ok", "miss", "uncertain"} or key in labels:
            raise ValueError(f"Invalid or duplicate manual label: {key}: {label}")
        labels[key] = label
    return labels


def compare(pairs):
    counts = dict(tp=0, fp=0, fn=0, tn=0, unassessed=0, unlabelled=0, reviewer_uncertain=0)
    for status, label in pairs:
        if status == "unassessed":
            counts["unassessed"] += 1
        if label is None:
            counts["unlabelled"] += 1
        elif label == "uncertain":
            counts["reviewer_uncertain"] += 1
        elif status == "suspect":
            counts["tp" if label == "miss" else "fp"] += 1
        elif status == "clear":
            counts["fn" if label == "miss" else "tn"] += 1
    tp, fp, fn = (counts[k] for k in ("tp", "fp", "fn"))
    return dict(counts, precision=tp / (tp + fp) if tp + fp else None,
                recall=tp / (tp + fn) if tp + fn else None)


def calibrate(args):
    labels = manual_labels(args.labels)
    baseline = [(meta, clip) for _, meta, clip in records(args.work) if meta["split"] == "calibration"]
    calibration_keys = {(meta["sample_id"], f"phone_{i:03d}") for meta, _ in baseline
                        for i, _ in enumerate(meta["phones"], 1)}
    gold = {labels.get(key) for key in calibration_keys}
    if not {"ok", "miss"} <= gold:
        write_json(args.output, dict(DEFAULT, calibration="defaults retained: both label classes required"))
        print("Kept defaults: calibration needs both manually confirmed normal and missed closures.")
        return
    options = [DEFAULT, *[{"jaw_min": jaw, "close_max": close}
                          for jaw in (0.10, 0.14, 0.18, 0.22) for close in (0.08, 0.12, 0.16)]]

    def objective(settings):
        summary = compare((event["status"], labels.get((meta["sample_id"], event["event_id"])))
                          for meta, clip in baseline for event in detect(clip, meta["phones"], settings))
        tp, fn, fp = (summary[key] for key in ("tp", "fn", "fp"))
        denom = 1.25 * tp + 0.25 * fn + fp
        return 1.25 * tp / denom if denom else 0

    best = max(options, key=objective)
    write_json(args.output, dict(best, calibration="max calibration F0.5; ties prefer defaults", f05=objective(best)))
    print(f"Locked calibration settings: {args.output}")


def summary(args):
    labels = manual_labels(args.labels)
    grouped = {}
    for sample in get_json(args.work / "manifest.json")["samples"]:
        group = grouped.setdefault(sample["split"], {"samples": 0, "bundle_missing": 0, "alignment_failed": 0,
                                                     "phones": 0, "suspects": 0, "_pairs": []})
        group["samples"] += 1
        path = bundle_dir(args.work, sample) / "review.qa.json"
        if not path.is_file():
            group["bundle_missing"] += 1
            continue
        report = get_json(path)
        group["alignment_failed"] += report["alignment_status"] != "aligned"
        for event in report["events"]:
            group["phones"] += 1
            group["suspects"] += event["status"] == "suspect"
            group["_pairs"].append((event["status"], labels.get((report["sample_id"], event["event_id"]))))
    for group in grouped.values():
        group.update(compare(group.pop("_pairs")))
    output = dict(schema="ailipsync.qa.summary.v1", splits=grouped)
    write_json(args.work / "summary.json", output)
    print(json.dumps(output, ensure_ascii=False, indent=2))


def default_runner():
    plugin_runner = ROOT / "Plugins/AILipSyncPlugin/ThirdParty/Win64/AILipSyncAudio2Face.exe"
    legacy_runner = ROOT / "ThirdParty/RunnerBuild/Release/AILipSyncAudio2Face.exe"
    if plugin_runner.exists() or not legacy_runner.exists():
        return plugin_runner
    return legacy_runner


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for function in (prepare, add, fixture, run, score, calibrate, summary):
        command = commands.add_parser(function.__name__)
        command.add_argument("--work", type=Path, default=WORK)
        command.set_defaults(function=function)
        if function in (prepare, run):
            command.add_argument("--dictionary", type=Path, default=EXTERNAL / "mandarin_china_mfa.dict")
        if function in (run, score, fixture):
            command.add_argument("--settings", type=Path)
        if function in (summary, calibrate):
            command.add_argument("--labels", type=Path, required=function is calibrate)
        if function is prepare:
            command.add_argument("--archive", type=Path, help="Use a previously downloaded pinned FLEURS dev archive.")
        elif function is add:
            command.add_argument("--wav", type=Path, required=True)
            command.add_argument("--text", required=True)
            command.add_argument("--tokens", help="Whitespace-separated dictionary words for MFA (recommended for polyphonic text).")
        elif function is run:
            command.add_argument("--acoustic", type=Path, default=EXTERNAL / "mandarin_mfa.zip")
            command.add_argument("--mfa", default="mfa")
            command.add_argument("--runner", type=Path, default=default_runner())
            command.add_argument("--model", type=Path, default=ROOT / "ThirdParty/Models/Claire/model.json")
            command.add_argument("--runtime-dir", type=Path, action="append")
            command.add_argument("--reuse-curves", action="store_true", help="Reuse only fingerprint-matched Claire output.")
        elif function is calibrate:
            command.add_argument("--output", type=Path, required=True)

    args = parser.parse_args()
    try:
        args.work = args.work.resolve()
        return args.function(args) or 0
    except (OSError, ImportError, ValueError, KeyError, subprocess.CalledProcessError) as exc:
        print(f"QA: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
