import copy
from pathlib import Path
import tempfile
import unittest
import wave

import closure_pilot as pilot
import lipsync_qa as qa


class ClosurePilotTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.events = [{"phone": "b", "status": "clear", "window_s": [8 / 60, 12 / 60],
                        "event_id": "phone_001", "word": "把", "start_s": 10 / 60, "end_s": 14 / 60}]

    def weights(self, count, events=None):
        windows = list(pilot.event_windows(self.events if events is None else events, 60, count))
        return pilot.envelope(windows, 60, count)

    def baseline_row(self, jaw=0.45):
        return [jaw, 0.2, 0.7, 0.0, 0.6] + [0.18] * (len(pilot.CONTROLS) - len(pilot.CLOSING_CONTROLS))

    def test_window_uses_two_smooth_transition_frames_and_does_not_stack(self):
        events = self.events + [dict(self.events[0], phone="p"), {
            "phone": "b", "status": "unassessed", "window_s": [0, 0.1],
        }]
        weights = self.weights(32, events)
        self.assertEqual([i for i, item in enumerate(weights) if item], list(range(7, 14)))
        self.assertLess(weights[7][0], weights[8][0])
        self.assertLess(weights[8][0], weights[9][0])
        self.assertEqual(weights[9], (1, 0, 0))
        self.assertAlmostEqual(weights[7][0], weights[13][0])
        clipped = self.weights(10, [dict(self.events[0], window_s=[0, 3 / 60], start_s=1 / 60, end_s=5 / 60)])
        self.assertEqual([i for i, item in enumerate(clipped) if item], list(range(5)))
        self.assertFalse(any(self.weights(32, [dict(self.events[0], window_s=[8 / 60, 9 / 60])])))

    def test_core_tracks_the_onset_and_never_edits_the_following_phone(self):
        short = dict(self.events[0], end_s=11.8 / 60, window_s=[8 / 60, 10.9 / 60])
        weights = self.weights(32, [short])
        self.assertEqual([i for i, item in enumerate(weights) if item and item[0] == 1], [9, 10])
        self.assertTrue(weights[11])
        self.assertFalse(any(weights[12:]))
        self.assertLess(weights[11][0], weights[10][0])

    def test_synthetic_edit_moves_toward_targets_only_in_assessed_windows(self):
        frames = [self.baseline_row() for _ in range(32)]
        weights = self.weights(len(frames))
        delta = pilot.synthetic_delta(frames, weights)
        out = pilot.shifted(frames, delta)
        self.assertEqual(out[0], frames[0])
        self.assertEqual(out[15:], frames[15:])
        self.assertAlmostEqual(out[10][0], 0.0)
        self.assertTrue(all(abs(x - 0.9) < 1e-12 for x in out[10][1:5]))
        self.assertTrue(all(abs(x - 0.009) < 1e-12 for x in out[10][5:]))
        already_closed = [[0.0, 0.95, 1.0, 0.9, 0.9] + [0.0] * (len(frames[0]) - 5) for _ in frames]
        self.assertFalse(any(any(row) for row in pilot.synthetic_delta(already_closed, weights)))

    def test_signed_native_values_are_preserved_outside_windows_and_fade_smoothly(self):
        frames = [[-0.01, -0.30, 1.05, 0.23, 0.40] + [-0.20] * (len(pilot.CONTROLS) - 5) for _ in range(32)]
        weights = self.weights(len(frames))
        out = pilot.shifted(frames, pilot.synthetic_delta(frames, weights))
        self.assertEqual(out[:6], frames[:6])
        self.assertEqual(out[15:], frames[15:])
        self.assertEqual(out[10][0], -0.01)
        self.assertEqual(out[10][2], 1.05)
        self.assertGreater(out[7][1], -0.30)
        self.assertLess(out[7][1], 0.1)
        self.assertAlmostEqual(out[10][1], 0.90)
        self.assertAlmostEqual(out[10][5], -0.01)

    def test_prediction_cannot_flip_signed_competing_controls_or_overdrive_lips(self):
        import numpy as np

        frame = [-0.02, 0.2, 0.7, 1.05, 0.6] + [0.4, -0.4] * 9
        frames = [frame[:] for _ in range(32)]
        weights = self.weights(len(frames))
        coefficients = np.zeros((len(frame) + 6, len(frame)))
        coefficients[0] = [-100, 100, -100, 100, 100] + [-100, 100] * 9
        out = pilot.checked_prediction(dict(frames=frames, weights=weights), coefficients)
        self.assertEqual(out[10], [-0.02, 1.0, 0.7, 1.05, 1.0] + [0.0] * 18)
        self.assertEqual(out[0], frame)
        self.assertGreater(out[7][5], 0.0)
        self.assertLess(out[7][6], 0.0)

    def test_split_groups_audio_text_and_speaker_transitively_and_is_stable(self):
        def row(i, text, audio, speaker):
            return dict(sample_id=i, transcript=text, audio_md5=audio, speaker=speaker)
        rows = [
            row("a1", "帮忙。", "aa", "actor1"), row("a2", "跑吧", "ab", "actor1"),
            row("a3", "帮忙", "ac", "actor2"), row("a4", "马", "ad", "actor2"),
            row("a5", "马跑", "ad", ""),
            row("b1", "八", "ba", "actor3"), row("b2", "怕", "bb", "actor3"),
            row("b3", "铺", "bc", "actor3"),
        ]
        actual = pilot.split_records(rows)
        self.assertEqual(actual, pilot.split_records(list(reversed(rows))))
        self.assertEqual({actual[f"a{i}"] for i in range(1, 6)}, {"train"})
        self.assertEqual({actual[f"b{i}"] for i in range(1, 4)}, {"holdout"})

    def test_prepare_does_not_modify_source_and_records_missing_audio(self):
        wav = self.root / "one.wav"
        with wave.open(str(wav), "wb") as stream:
            stream.setparams((1, 2, 16_000, 0, "NONE", "not compressed"))
            stream.writeframes(bytes(16_000 * 2))
        before = qa.digest(wav)
        manifest = self.root / "inputs.json"
        qa.write_json(manifest, [
            dict(id="line_01", wav="one.wav", text="妈妈。", speaker=" A "),
            dict(id="line_02", wav="missing.wav", text="跑慢点", tokens="跑 慢 点"),
        ])
        work = self.root / "new_run"
        pilot.prepare(work, manifest, self.root)
        actual = pilot.pilot_manifest(work)
        self.assertEqual(actual["samples"][0]["alignment_text"], "妈 妈")
        self.assertEqual(actual["samples"][0]["speaker"], "a")
        self.assertIn("line_02", actual["import_failures"])
        self.assertEqual(qa.digest(wav), before)
        with self.assertRaises(FileExistsError):
            pilot.prepare(work, manifest, self.root)

    def test_manifest_rejects_paths_outside_root_and_casefold_collisions(self):
        manifest = self.root / "inputs.json"
        entry = dict(id="line", wav="../elsewhere.wav", text="妈妈")
        qa.write_json(manifest, [entry])
        with self.assertRaisesRegex(ValueError, "outside"):
            list(pilot.read_input(manifest, self.root))
        qa.write_json(manifest, [dict(entry, wav="one.wav"), dict(entry, id="Line", wav="two.wav")])
        with self.assertRaisesRegex(ValueError, "duplicate"):
            list(pilot.read_input(manifest, self.root))

    def test_fleurs_filters_old_ids_wavs_and_duplicate_text_before_prioritizing(self):
        old = {"samples": [{"text_id": "100", "original_file": "100.wav", "transcript": "妈妈"}]}
        lexicon = {"啪": {"pʰ"}, "妈": {"m"}, "包": {"p"}}
        rows = [
            "100\t101.wav\t包包\t包\t0\t64000\t0",
            "102\t100.wav\t包包\t包\t0\t64000\t0",
            "103\t103.wav\t妈妈！\t妈\t0\t64000\t0",
            "104\t104.wav\t啪包\t啪 包\t0\t176000\t0",
            "105\t105.wav\t包啪\t包\t0\t64000\t0",
            "106\t106.wav\t妈包\t妈 包\t0\t176000\t0",
            "107\t107.wav\t包啪。\t包\t0\t192000\t0",
        ]
        self.assertEqual([r["text_id"] for r in pilot.fleurs_candidates(rows, old, lexicon)], ["105", "104", "106"])

    def fixture(self, work, count):
        samples = []
        for i in range(count):
            sample_id = f"line_{i:02}"
            directory = work / "bundles" / sample_id
            directory.mkdir(parents=True)
            (directory / "input.wav").write_bytes(f"test fixture {i}".encode())
            (directory / "curves.json").write_bytes(f"test fixture curves {i}".encode())
            audio_md5 = qa.digest(directory / "input.wav", "md5")
            curve_md5 = qa.digest(directory / "curves.json", "md5")
            sample = dict(sample_id=sample_id, audio_md5=audio_md5, transcript=f"试样{i}跑", speaker="")
            samples.append(sample)
            qa.write_json(directory / "review.qa.json", dict(
                schema=qa.SCHEMA, alignment_status="aligned", curve_md5=curve_md5,
                events=[dict(self.events[0], phone=pilot.PHONES[i % 3])], **sample,
            ))
            qa.write_json(directory / "native_original.json", dict(
                schema=pilot.NATIVE, variant="original", sample_id=sample_id, pose="/fixture/pose", mesh="/fixture/mesh",
                audio_md5=audio_md5, curve_md5=curve_md5, fps=60, channels=pilot.CONTROLS,
                report_md5=qa.digest(directory / "review.qa.json", "md5"),
                frames=[self.baseline_row(0.19 + 0.008*i) for _ in range(32)],
            ))
        qa.write_json(work / "manifest.json", dict(source={"name": pilot.SOURCE}, samples=samples,
                                                   import_failures={"failed_import": "not found"}))
        pilot.queue_export(work)
        qa.write_json(work / "closure_export_result.json", dict(
            schema=pilot.JOBS, mode="export", samples={row["sample_id"]: {} for row in samples},
        ))
        return samples

    def test_trial_runs_without_leakage_reports_active_mae_and_is_reproducible(self):
        outcomes = []
        for run in ("trial_a", "trial_b"):
            work = self.root / run
            self.fixture(work, 30)
            pilot.fit(work)
            summary = qa.get_json(work / "closure_summary.json")
            self.assertEqual(summary["valid_samples"], 30)
            self.assertEqual(summary["split_counts"], {"train": 24, "holdout": 6})
            self.assertEqual(summary["holdout_active_scalar_count"], 6 * 7 * len(pilot.CONTROLS))
            self.assertLess(summary["holdout_active_mae_model"], summary["holdout_active_mae_no_edit"])
            self.assertEqual(len(set(summary["preview_samples"])), 5)
            self.assertEqual(summary["preview_shortfall"], 0)
            self.assertEqual(summary["holdout_core_controls"]["frames"], 18)
            self.assertLess(summary["holdout_core_controls"]["opposing_controls"]["model_abs_mean"], 0.03)
            self.assertEqual(summary["label_source"], "synthetic")
            pilot.apply_model(work, work / "closure_model.json", verify_holdout=True)
            selected = work / "bundles" / summary["preview_samples"][0]
            baseline = qa.get_json(selected / "native_original.json")["frames"]
            for variant in ("script", "model"):
                snapshot = qa.get_json(selected / f"native_{variant}.json")
                self.assertEqual(snapshot["reference_md5"], qa.digest(selected / "native_original.json", "md5"))
                self.assertEqual(snapshot["frames"][:6], baseline[:6])
                self.assertEqual(snapshot["frames"][15:], baseline[15:])
            outcomes.append((summary, qa.get_json(work / "closure_model.json")))
        self.assertEqual(*outcomes)

    def test_comparison_selects_five_distinct_clips_and_covers_available_phones(self):
        work = self.root / "comparison"
        self.fixture(work, 8)
        _, records, skipped = pilot.collect_records(work)
        self.assertEqual(len(records), 8)
        self.assertEqual(set(skipped), {"failed_import"})
        rows = pilot.comparison_frames(records)
        self.assertEqual(len(rows), 5)
        self.assertEqual(len({row["sample_id"] for row in rows}), 5)
        self.assertEqual({row["phone"] for row in rows}, set(pilot.PHONES))

    def test_reuse_rejects_wrong_rig_and_unaligned_data(self):
        trained = self.root / "trained"
        self.fixture(trained, 30)
        pilot.fit(trained)
        work = self.root / "application"
        self.fixture(work, 3)
        wrong = work / "bundles" / "line_00" / "native_original.json"
        qa.write_json(wrong, {**qa.get_json(wrong), "mesh": "/fixture/other"})
        unaligned = work / "bundles" / "line_01" / "review.qa.json"
        qa.write_json(unaligned, {**qa.get_json(unaligned), "alignment_status": "unassessed"})
        pilot.apply_model(work, trained / "closure_model.json")
        report = qa.get_json(work / "closure_apply_summary.json")
        self.assertEqual(report["applied"], 1)
        self.assertEqual(report["preview_shortfall"], 4)
        self.assertIn("rig", report["skipped"]["line_00"])
        self.assertIn("Unaligned", report["skipped"]["line_01"])
        self.assertFalse(wrong.with_name("native_model.json").exists())
        self.assertFalse(unaligned.with_name("native_model.json").exists())

    def test_load_model_requires_the_current_schema(self):
        model = Path(pilot.__file__).with_name("Models") / "taro_mandarin_closure.json"
        _, coefficients = pilot.load_model(model)
        self.assertEqual(coefficients.shape, (29, 23))
        unsupported = self.root / "unsupported.json"
        qa.write_json(unsupported, {**qa.get_json(model), "schema": "unsupported"})
        with self.assertRaisesRegex(ValueError, "Taro closure weight file"):
            pilot.load_model(unsupported)

    def test_native_export_requires_the_current_schema_and_all_controls(self):
        work = self.root / "unsupported_export"
        self.fixture(work, 1)
        baseline = work / "bundles" / "line_00" / "native_original.json"
        clip = qa.get_json(baseline)
        qa.write_json(baseline, {**clip, "schema": "unsupported"})
        _, records, skipped = pilot.collect_records(work)
        self.assertEqual(records, [])
        self.assertIn("Re-export", skipped["line_00"])

        qa.write_json(baseline, {**clip, "channels": pilot.CLOSING_CONTROLS})
        _, records, skipped = pilot.collect_records(work)
        self.assertEqual(records, [])
        self.assertIn("Taro controls", skipped["line_00"])

    def test_reuse_reviewed_miss_is_evaluation_only_and_samples_the_labeled_onset(self):
        source = self.root / "original"
        self.fixture(source, 4)
        manifest = qa.get_json(source / "manifest.json")
        for sample in manifest["samples"]:
            del sample["audio_md5"]
        qa.write_json(source / "manifest.json", {**manifest, "source": {"name": "Visual benchmark"}})
        labels = self.root / "labels.json"
        qa.write_json(labels, [{"sample_id": "line_01", "event_id": "phone_001", "word": "把",
                               "start_s": 10 / 60, "label": "miss"}])
        work = self.root / "review"
        pilot.reuse_aligned(work, source, labels)
        with self.assertRaisesRegex(ValueError, "excluded from fitting"):
            pilot.fit(work)
        dst = work / "bundles" / "line_01"
        self.assertFalse((dst / "native_original.json").exists())
        self.assertEqual(qa.digest(dst / "curves.json"), qa.digest(source / "bundles" / "line_01" / "curves.json"))
        qa.write_json(dst / "native_original.json",
                      qa.get_json(source / "bundles" / "line_01" / "native_original.json"))
        pilot.queue_export(work)
        qa.write_json(work / "closure_export_result.json", dict(
            schema=pilot.JOBS, mode="export", samples={"line_01": {}},
        ))
        manifest, records, _ = pilot.collect_records(work)
        example, = pilot.comparison_frames(records, manifest["review_events"])
        self.assertEqual((example["phone"], example["closure"]), ("p", 10))
        self.assertTrue(example["visually_reviewed_miss"])
        self.assertIsNone(records[0]["weights"][example["release"]])

    def test_invalid_exports_and_small_datasets_report_gaps_without_a_model(self):
        work = self.root / "too_small"
        self.fixture(work, 3)
        stale = work / "bundles" / "line_00" / "native_original.json"
        wrong = copy.deepcopy(qa.get_json(stale))
        wrong["audio_md5"] = "wrong"
        qa.write_json(stale, wrong)
        pilot.fit(work)
        summary = qa.get_json(work / "closure_summary.json")
        self.assertEqual(summary["status"], "insufficient_data")
        self.assertEqual(summary["valid_samples"], 2)
        self.assertIn("line_00", summary["skipped"])
        self.assertTrue((work / "bundles" / "line_01" / "native_delta.json").is_file())
        self.assertFalse((work / "closure_model.json").exists())
        self.assertFalse((work / "closure_preview.json").exists())


if __name__ == "__main__":
    unittest.main()
