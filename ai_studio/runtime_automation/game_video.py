"""Record a running game through its own DevAPI recorder and check the saved MP4."""
from __future__ import annotations

import array
from contextlib import contextmanager
from fractions import Fraction
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
from typing import Any, Iterator


def _decode(path: Path, options: list[str], consume):
    with tempfile.TemporaryFile() as errors:
        process = subprocess.Popen(
            ["ffmpeg", "-v", "error", "-xerror", "-i", str(path), *options, "pipe:1"],
            stdout=subprocess.PIPE, stderr=errors,
        )
        try:
            result = consume(process.stdout)
            status = process.wait()
            if status:
                errors.seek(0)
                raise RuntimeError("recording decode failed: " + errors.read(4000).decode("utf-8", errors="replace"))
            return result
        finally:
            process.stdout.close()
            if process.poll() is None:
                process.kill()
                process.wait()


def _video_stats(stream):
    frames = 0
    hashes = set()
    previous = None
    repeated = longest = 0
    previous_pts = None
    step = None
    for raw in stream:
        line = raw.decode("ascii").strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(",")
        if len(parts) != 6:
            raise RuntimeError("unexpected decoded frame checksum record")
        pts = int(parts[2])
        if previous_pts is not None:
            delta = pts - previous_pts
            if delta <= 0 or (step is not None and delta != step):
                raise RuntimeError("recording video timestamps are not uniformly increasing")
            step = delta
        previous_pts = pts
        digest = parts[-1].strip()
        hashes.add(digest)
        repeated = repeated + 1 if digest == previous else 1
        longest = max(longest, repeated)
        previous = digest
        frames += 1
    return {"decoded_frames": frames, "distinct_frames": len(hashes), "longest_identical_run": longest}


def _audio_stats(stream):
    samples = 0
    square_sum = 0.0
    peak = 0.0
    for data in iter(lambda: stream.read(65536), b""):
        block = array.array("f")
        block.frombytes(data)
        if sys.byteorder != "little":
            block.byteswap()
        for value in block:
            if not math.isfinite(value):
                raise RuntimeError("decoded recording audio contains non-finite samples")
            peak = max(peak, abs(value))
            square_sum += value * value
        samples += len(block)
    if samples % 2:
        raise RuntimeError("decoded recording audio has an incomplete stereo frame")
    rms = math.sqrt(square_sum / max(1, samples))
    return {"decoded_audio_frames": samples // 2, "peak": peak,
            "rms_dbfs": 20 * math.log10(max(1e-12, rms))}


def validate_receipt(receipt: object, *, fps: int) -> dict:
    """Check the recorder's own account of a take: frames, sound and the drift between them."""
    if not isinstance(receipt, dict):
        raise RuntimeError("game.record.stop returned a non-object receipt")
    required = ("frames", "audio_frames", "max_drift_ms", "tail_delta_ms", "valid")
    missing = [key for key in required if key not in receipt]
    if missing:
        raise RuntimeError("game.record.stop receipt is missing: " + ", ".join(missing))
    frames = receipt["frames"]
    audio_frames = receipt["audio_frames"]
    if not isinstance(frames, int) or isinstance(frames, bool) or frames <= 0:
        raise RuntimeError("game.record.stop receipt has an invalid video frame count")
    if not isinstance(audio_frames, int) or isinstance(audio_frames, bool) or audio_frames <= 0:
        raise RuntimeError("game.record.stop receipt has no audio frames")
    for key in ("max_drift_ms", "tail_delta_ms"):
        value = receipt[key]
        if not isinstance(value, (int, float)) or isinstance(value, bool) or not math.isfinite(value):
            raise RuntimeError(f"game.record.stop receipt has an invalid {key}")
    if receipt["max_drift_ms"] < 0:
        raise RuntimeError("game.record.stop receipt has a negative max drift")
    if receipt["max_drift_ms"] > 100 or abs(receipt["tail_delta_ms"]) > 100 + 1000 / fps:
        raise RuntimeError("game.record.stop reports excessive audiovisual clock drift")
    tail = (audio_frames / 48000 - frames / fps) * 1000
    if abs(tail - receipt["tail_delta_ms"]) > .01:
        raise RuntimeError("game.record.stop tail difference disagrees with sample/frame counts")
    if receipt["valid"] is not True:
        raise RuntimeError("game.record.stop marked the audiovisual take invalid")
    return receipt


def validate_media(
    path: Path, *, width: int, height: int, fps: int, receipt: dict,
    expect_motion: bool = False, expect_audio: bool = False,
    max_freeze_seconds: float | None = None,
) -> dict:
    """Decode both streams; static/muted takes are allowed unless the caller expects activity."""
    path = Path(path)
    if not path.is_file() or not path.stat().st_size:
        raise RuntimeError("the recorder did not produce a nonempty MP4")
    info = json.loads(subprocess.run(
        ["ffprobe", "-v", "error", "-show_streams", "-of", "json", str(path)],
        check=True, capture_output=True, text=True,
    ).stdout)
    video = [x for x in info.get("streams", []) if x.get("codec_type") == "video"]
    audio = [x for x in info.get("streams", []) if x.get("codec_type") == "audio"]
    if len(video) != 1 or len(audio) != 1:
        raise RuntimeError("the MP4 must contain one video and one audio stream")
    video, audio = video[0], audio[0]
    if video.get("codec_name") != "h264" or audio.get("codec_name") != "aac":
        raise RuntimeError("the MP4 must contain H.264 video and AAC audio")
    if (video.get("width"), video.get("height")) != (width, height):
        raise RuntimeError("recorded video dimensions do not match the requested framebuffer")
    if Fraction(video.get("avg_frame_rate", "0")) != fps:
        raise RuntimeError("recorded video frame rate differs from the requested rate")
    if int(audio.get("sample_rate", 0)) != 48000 or audio.get("channels") != 2:
        raise RuntimeError("recorded audio must be 48 kHz stereo")
    try:
        video_start = float(video.get("start_time", "nan"))
        audio_start = float(audio.get("start_time", "nan"))
    except (TypeError, ValueError) as error:
        raise RuntimeError("recording stream start timestamps are unavailable") from error
    if not math.isfinite(video_start) or not math.isfinite(audio_start):
        raise RuntimeError("recording stream start timestamps are unavailable")
    start_skew_ms = (audio_start - video_start) * 1000
    if abs(start_skew_ms) > 100 + 1000 / fps:
        raise RuntimeError("recorded audio/video start timestamps are misaligned")
    frames = _decode(path, ["-map", "0:v:0", "-an", "-fps_mode", "passthrough", "-f", "framemd5"], _video_stats)
    sound = _decode(path, ["-map", "0:a:0", "-vn", "-f", "f32le", "-ac", "2", "-ar", "48000"], _audio_stats)
    if frames["decoded_frames"] <= 0 or sound["decoded_audio_frames"] <= 0:
        raise RuntimeError("recording has an empty decoded media stream")
    if frames["decoded_frames"] != receipt["frames"]:
        raise RuntimeError("decoded video frame count differs from the recorder receipt")
    # The encoder pads the audio to a video-frame boundary and AAC codes full blocks.
    expected_audio = max(receipt["audio_frames"], receipt["frames"] * 48000 / fps)
    if abs(sound["decoded_audio_frames"] - expected_audio) > 2048:
        raise RuntimeError("decoded audio length differs from the captured mix beyond AAC padding")
    ratio = frames["distinct_frames"] / max(1, frames["decoded_frames"])
    if expect_motion and ratio < .8:
        raise RuntimeError(f"recorded motion has only {ratio:.1%} distinct decoded frames")
    freeze = (frames["longest_identical_run"] - 1) / fps
    if max_freeze_seconds is not None and freeze > max_freeze_seconds:
        raise RuntimeError(f"recording contains a {freeze:.3f}s identical-frame freeze")
    if expect_audio and (sound["peak"] <= .001 or sound["rms_dbfs"] <= -70):
        raise RuntimeError("recording expected audible game sound but decoded only silence or a near-silent signal")
    return {"video_codec": video["codec_name"], "audio_codec": audio["codec_name"],
            "width": width, "height": height, "fps": fps, "audio_rate": 48000, "channels": 2,
            **frames, **sound, "distinct_ratio": ratio, "longest_freeze_seconds": freeze,
            "track_start_skew_ms": start_skew_ms,
            "expect_motion": expect_motion, "expect_audio": expect_audio}


def unlock_sound(game: Any) -> None:
    """The recorder refuses to start until some player input has unlocked the sound."""
    game.result("input.key", {"key": "W", "hold": 2})
    game.wait_frames(3)


@contextmanager
def record(game: Any, path: Path, *, fps: int = 60, **expect: Any) -> Iterator[dict[str, Any]]:
    """Record what happens inside the block; the game must run in real time with its sound unlocked.

    The yielded dict holds `path`, and after the block `receipt` and `media`. `expect` goes to `validate_media`.
    """
    path = Path(path).resolve()
    view = game.result("view")
    size = {"width": view.get("fb_width", 0), "height": view.get("fb_height", 0)}
    if min(size.values()) < 2:
        raise RuntimeError("the game window is minimized; restore it before recording")
    take: dict[str, Any] = {"path": str(path)}
    game.result("game.record.start", {"name": str(path), "fps": fps})
    try:
        yield take
    finally:
        receipt = game.result("game.record.stop")
    take["receipt"] = validate_receipt(receipt, fps=fps)
    take["media"] = validate_media(path, fps=fps, receipt=receipt, **size, **expect)
