import json
import tempfile
import unittest
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

from ai_studio.assets.tools.image.generate.generate import (
    GenerationError,
    build_command,
    cut_out,
    generated_image,
    thread_id,
)


class GenerateTest(unittest.TestCase):
    def test_codex_stays_sandboxed_and_reads_prompt_from_stdin(self):
        command = build_command("codex", model="m", refs=[Path("a.png")], workdir=Path("w"))
        self.assertEqual(command[command.index("-s") + 1], "read-only")
        self.assertFalse([arg for arg in command if "dangerously" in arg])
        self.assertEqual(command[-1], "-")

    def test_thread_id_skips_other_output(self):
        events = "warning\n" + json.dumps({"type": "thread.started", "thread_id": "t1"})
        self.assertEqual(thread_id(events), "t1")
        with self.assertRaises(GenerationError):
            thread_id("warning")

    def test_only_an_image_of_this_thread_counts(self):
        with tempfile.TemporaryDirectory() as home:
            other = Path(home) / "generated_images" / "other"
            other.mkdir(parents=True)
            (other / "x.png").write_bytes(b"x")
            with self.assertRaises(GenerationError):
                generated_image(Path(home), "t1")

    def test_cut_reports_soft_edges_only_when_present(self):
        with tempfile.TemporaryDirectory() as folder:
            source, out = Path(folder) / "s.png", Path(folder) / "o.png"
            image = Image.new("RGB", (640, 640), (250, 8, 250))
            ImageDraw.Draw(image).ellipse((160, 160, 480, 480), fill=(60, 120, 60))
            image.save(source)
            self.assertFalse(cut_out(source, out)["soft"])
            with Image.open(out) as cut:
                self.assertEqual((cut.getpixel((0, 0))[3], cut.getpixel((320, 320))[3]), (0, 255))
            image.filter(ImageFilter.GaussianBlur(40)).save(source)
            self.assertTrue(cut_out(source, out)["soft"])


if __name__ == "__main__":
    unittest.main()
