import array
import io
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

try:
    from . import game_video as media
except ImportError:
    import game_video as media

_audio_stats, _video_stats = media._audio_stats, media._video_stats


class DecodedMediaTests(unittest.TestCase):
    def test_video_counts_real_changes_and_freezes(self):
        stream = io.BytesIO(b"#tb 0: 1/60\n0,0,0,1,8,a\n0,1,1,1,8,a\n0,2,2,1,8,b\n")
        self.assertEqual(_video_stats(stream), {"decoded_frames": 3, "distinct_frames": 2, "longest_identical_run": 2})

    def test_video_rejects_timestamp_gaps_and_reversal(self):
        for pts in ("3", "0"):
            with self.subTest(pts=pts), self.assertRaises(RuntimeError):
                _video_stats(io.BytesIO(f"0,0,0,1,8,a\n0,1,1,1,8,b\n0,2,{pts},1,8,c\n".encode()))

    def test_audio_measures_stereo_and_silence(self):
        values = array.array("f", [.5, -.5, .5, -.5])
        sound = _audio_stats(io.BytesIO(values.tobytes()))
        self.assertEqual(sound["decoded_audio_frames"], 2)
        self.assertEqual(sound["peak"], .5)
        self.assertAlmostEqual(sound["rms_dbfs"], -6.0206, places=4)
        self.assertLess(_audio_stats(io.BytesIO(bytes(16)))["rms_dbfs"], -100)

    def test_audio_rejects_nonfinite_or_incomplete_stereo(self):
        for values in ([float("nan"), 0], [float("inf"), 0], [.5]):
            with self.subTest(values=values), self.assertRaises(RuntimeError):
                _audio_stats(io.BytesIO(array.array("f", values).tobytes()))


class MediaContractTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "take.mp4"
        self.path.write_bytes(b"fixture")
        self.info = {"streams": [
            {"codec_type": "video", "codec_name": "h264", "width": 640, "height": 360, "avg_frame_rate": "60/1", "start_time": "0"},
            {"codec_type": "audio", "codec_name": "aac", "sample_rate": "48000", "channels": 2, "start_time": "0"},
        ]}
        self.frames = {"decoded_frames": 60, "distinct_frames": 60, "longest_identical_run": 1}
        self.sound = {"decoded_audio_frames": 48128, "peak": .25, "rms_dbfs": -20}

    def validate(self, **kwargs):
        with patch.object(media.subprocess, "run", return_value=SimpleNamespace(stdout=json.dumps(self.info))), \
             patch.object(media, "_decode", side_effect=[self.frames, self.sound]):
            return media.validate_media(self.path, width=640, height=360, fps=60,
                                               receipt={"frames": 60, "audio_frames": 48000}, **kwargs)

    def test_accepts_aac_padding_with_real_decoded_frames(self):
        self.assertEqual(self.validate(expect_audio=True, expect_motion=True)["decoded_audio_frames"], 48128)

    def test_silent_static_take_requires_explicit_activity_expectation(self):
        self.frames["distinct_frames"] = 1
        self.sound.update(peak=0, rms_dbfs=-240)
        self.validate()
        for expectation in ({"expect_audio": True}, {"expect_motion": True}):
            with self.assertRaises(RuntimeError):
                self.validate(**expectation)

    def test_rejects_truncated_decoded_video_and_audio(self):
        self.frames["decoded_frames"] = 59
        with self.assertRaises(RuntimeError):
            self.validate()
        self.frames["decoded_frames"] = 60
        self.sound["decoded_audio_frames"] = 24000
        with self.assertRaises(RuntimeError):
            self.validate()

    def test_rejects_wrong_size_rate_codec_or_channels(self):
        for index, key, value in [(0, "width", 320), (0, "avg_frame_rate", "30/1"),
                                  (0, "codec_name", "vp9"), (1, "channels", 1),
                                  (1, "sample_rate", "44100")]:
            with self.subTest(key=key):
                original = self.info["streams"][index][key]
                self.info["streams"][index][key] = value
                with self.assertRaises(RuntimeError):
                    self.validate()
                self.info["streams"][index][key] = original

    def test_rejects_missing_audio_stream(self):
        self.info["streams"].pop()
        with self.assertRaises(RuntimeError):
            self.validate()

    def test_rejects_delayed_audio_even_when_lengths_and_frame_counts_match(self):
        self.info["streams"][1]["start_time"] = ".25"
        with self.assertRaisesRegex(RuntimeError, "timestamps are misaligned"):
            self.validate()


RECEIPT = {"frames": 60, "audio_frames": 48000, "max_drift_ms": 2.0, "tail_delta_ms": 0.0, "valid": True}


class FakeRecorder:
    def __init__(self, receipt=RECEIPT, width=640):
        self.receipt, self.width, self.calls = receipt, width, []

    def result(self, method, params=None):
        self.calls.append(method)
        return {"view": {"fb_width": self.width, "fb_height": 360}, "game.record.stop": self.receipt}.get(method, {})


class RecordTests(unittest.TestCase):
    def test_receipt_rejects_drift_silence_and_an_invalid_take(self):
        self.assertEqual(media.validate_receipt(RECEIPT, fps=60), RECEIPT)
        for change in ({"max_drift_ms": 101}, {"audio_frames": 0}, {"frames": 0}, {"valid": False},
                       {"tail_delta_ms": 5}, {"max_drift_ms": float("nan")}):
            with self.subTest(change=change), self.assertRaises(RuntimeError):
                media.validate_receipt({**RECEIPT, **change}, fps=60)
        with self.assertRaisesRegex(RuntimeError, "missing: valid"):
            media.validate_receipt({k: v for k, v in RECEIPT.items() if k != "valid"}, fps=60)

    def test_a_take_is_checked_at_the_window_size(self):
        game = FakeRecorder()
        with patch.object(media, "validate_media", return_value={"ok": 1}) as check:
            with media.record(game, Path("take.mp4"), fps=60, expect_motion=True) as take:
                self.assertNotIn("media", take)
        self.assertEqual(take["media"], {"ok": 1})
        self.assertEqual({k: check.call_args.kwargs[k] for k in ("width", "height", "expect_motion")},
                         {"width": 640, "height": 360, "expect_motion": True})

    def test_a_failed_block_stops_the_recorder_and_keeps_its_own_error(self):
        game = FakeRecorder(receipt=None)
        with self.assertRaisesRegex(ValueError, "script"), media.record(game, Path("take.mp4")):
            raise ValueError("script")
        self.assertEqual(game.calls[-1], "game.record.stop")

    def test_a_minimized_window_is_refused_before_recording(self):
        game = FakeRecorder(width=0)
        with self.assertRaisesRegex(RuntimeError, "minimized"), media.record(game, Path("take.mp4")):
            pass
        self.assertNotIn("game.record.start", game.calls)


if __name__ == "__main__":
    unittest.main()
