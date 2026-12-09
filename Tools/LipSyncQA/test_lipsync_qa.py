import json
import tempfile
import unittest
from pathlib import Path

from lipsync_qa import DEFAULT, compare, detect, read_mfa


class ClosureTest(unittest.TestCase):
    def setUp(self):
        self.phone = dict(phone="p", word="怕", start_s=0.15, end_s=0.24)
        self.clip = dict(schema="ailipsync.arkit52.v1", fps=60,
                         channels=["mouthClose", "jawOpen"], frames=[[0.05, 0.4] for _ in range(20)])

    def classify(self):
        return detect(self.clip, [self.phone], DEFAULT)[0]

    def test_persistent_gap_flagged_on_existing_frame(self):
        event = self.classify()
        self.assertEqual(event["status"], "suspect")
        self.assertEqual(round(event["anchor_s"] * 60), event["anchor_s"] * 60)
        self.assertLessEqual(event["window_s"][0], event["anchor_s"])
        self.assertLessEqual(event["anchor_s"], event["window_s"][1])

    def test_a_closing_frame_disarms_alert(self):
        self.clip["frames"][9][0] = 0.7
        self.assertEqual(self.classify()["status"], "clear")

    def test_closed_jaw_is_not_a_missed_closure(self):
        for frame in self.clip["frames"]:
            frame[1] = 0.04
        self.assertEqual(self.classify()["status"], "clear")

    def test_unavailable_windows_are_unassessed(self):
        self.clip["frames"] = self.clip["frames"][:8]
        self.assertEqual(self.classify()["status"], "unassessed")
        self.clip["frames"] = [[0.05, 0.4] for _ in range(20)]
        self.phone.update(start_s=0.0, end_s=0.025)
        self.assertEqual(self.classify()["status"], "unassessed")
        self.phone.update(start_s=0.15, end_s=0.24, word="")
        self.assertEqual(self.classify()["status"], "unassessed")


class AlignmentAndEvaluationTest(unittest.TestCase):
    def test_ipa_matches_written_pinyin_onset(self):
        with tempfile.TemporaryDirectory() as folder:
            data = Path(folder) / "alignment.json"
            data.write_text(json.dumps({"tiers": {
                "spk - phones": {"entries": [[0.1, 0.2, "p"], [0.4, 0.5, "pʰ"], [0.7, 0.8, "m"]]},
                "spk - words": {"entries": [[0.1, 0.35, "爸"], [0.4, 0.65, "怕"], [0.7, 0.95, "妈"]]},
            }}), encoding="utf-8")
            self.assertEqual([(p["phone"], p["word"]) for p in read_mfa(data)],
                             [("b", "爸"), ("p", "怕"), ("m", "妈")])
            with self.assertRaises(FileNotFoundError):
                read_mfa(data.with_suffix(".missing"))

    def test_denominators_exclude_uncertain_unlabelled_and_unassessed(self):
        result = compare([("suspect", "miss"), ("suspect", "ok"), ("clear", "miss"), ("clear", "ok"),
                          ("unassessed", "miss"), ("clear", "uncertain"), ("suspect", None)])
        self.assertEqual((result["tp"], result["fp"], result["fn"], result["tn"]), (1, 1, 1, 1))
        self.assertEqual((result["unassessed"], result["unlabelled"], result["reviewer_uncertain"]), (1, 1, 1))
        self.assertEqual((result["precision"], result["recall"]), (0.5, 0.5))
        self.assertIsNone(compare([])["recall"])


if __name__ == "__main__":
    unittest.main()
