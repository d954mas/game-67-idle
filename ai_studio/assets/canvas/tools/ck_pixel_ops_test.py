import json
import tempfile
import unittest
from pathlib import Path

from PIL import Image

from ai_studio.assets.canvas.tools.ck_pixel_ops import (
    compose_regions,
    run,
)


class ComposeRegionsTest(unittest.TestCase):
    """Region-scoped corridorkey composite: source outside regions, CK result inside."""

    def test_rect_region_inside_vs_outside(self) -> None:
        width, height = 20, 20
        source = Image.new("RGBA", (width, height), (255, 0, 255, 255))
        keyed = Image.new("RGBA", (width, height), (10, 20, 30, 128))
        regions = [{"id": "r1", "rect": [4, 4, 8, 8]}]

        out, reports = compose_regions(source, keyed, regions)

        self.assertEqual(reports, [{"id": "r1", "rect": [4, 4, 8, 8]}])
        self.assertEqual(out.getpixel((6, 6)), (10, 20, 30, 128), "inside the region: CK result pixel")
        self.assertEqual(out.getpixel((15, 15)), (255, 0, 255, 255), "outside the region: original source, untouched")

    def test_polygon_masks_within_the_rect(self) -> None:
        width, height = 20, 20
        source = Image.new("RGBA", (width, height), (255, 0, 255, 255))
        keyed = Image.new("RGBA", (width, height), (10, 20, 30, 200))
        # Triangle covering the top-left of the full-size rect.
        regions = [{"id": "tri", "rect": [0, 0, width, height], "polygon": [[0, 0], [width, 0], [0, height]]}]

        out, _ = compose_regions(source, keyed, regions)

        self.assertEqual(out.getpixel((2, 2)), (10, 20, 30, 200), "inside the polygon: CK result")
        self.assertEqual(out.getpixel((18, 18)), (255, 0, 255, 255), "inside rect but outside polygon: source kept")

    def test_rejects_keyed_size_mismatch(self) -> None:
        source = Image.new("RGBA", (10, 10), (255, 0, 255, 255))
        keyed = Image.new("RGBA", (12, 10), (0, 0, 0, 0))
        with self.assertRaises(ValueError):
            compose_regions(source, keyed, [{"id": "r1", "rect": [0, 0, 5, 5]}])


class RunSpecTest(unittest.TestCase):
    """The --spec CLI entry (run()): file I/O, report writing, loud refusals."""

    def test_run_hue_shift_writes_output_and_report(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "source.png"
            Image.new("RGB", (4, 4), (255, 0, 255)).save(source)
            output = root / "out.png"
            report_path = root / "report.json"

            report = run({"op": "hue_shift", "source": str(source), "output": str(output), "report": str(report_path)})

            self.assertTrue(output.exists())
            self.assertEqual(report["op"], "hue_shift")
            self.assertTrue(report_path.exists())
            saved = json.loads(report_path.read_text(encoding="utf-8"))
            self.assertEqual(saved["op"], "hue_shift")

    def test_run_compose_regions_writes_output_and_report(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "s.png"
            keyed = root / "k.png"
            Image.new("RGBA", (10, 10), (255, 0, 255, 255)).save(source)
            Image.new("RGBA", (10, 10), (1, 2, 3, 250)).save(keyed)
            output = root / "out.png"

            report = run(
                {
                    "op": "compose_regions",
                    "source": str(source),
                    "keyed": str(keyed),
                    "regions": [{"id": "r1", "rect": [0, 0, 5, 5]}],
                    "output": str(output),
                }
            )

            self.assertTrue(output.exists())
            self.assertEqual(report["region_count"], 1)
            out_img = Image.open(output).convert("RGBA")
            self.assertEqual(out_img.getpixel((1, 1)), (1, 2, 3, 250))
            self.assertEqual(out_img.getpixel((8, 8)), (255, 0, 255, 255))

    def test_run_unknown_op_raises(self) -> None:
        with self.assertRaises(ValueError):
            run({"op": "nonsense", "source": "x", "output": "y"})

    def test_run_hue_shift_missing_source_raises(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            missing = Path(tmp) / "missing.png"
            with self.assertRaises(FileNotFoundError):
                run({"op": "hue_shift", "source": str(missing), "output": str(Path(tmp) / "out.png")})

    def test_run_compose_regions_empty_regions_raises(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "s.png"
            keyed = root / "k.png"
            Image.new("RGBA", (4, 4), (255, 0, 255, 255)).save(source)
            Image.new("RGBA", (4, 4), (0, 0, 0, 0)).save(keyed)
            with self.assertRaises(ValueError):
                run(
                    {
                        "op": "compose_regions",
                        "source": str(source),
                        "keyed": str(keyed),
                        "regions": [],
                        "output": str(root / "out.png"),
                    }
                )


if __name__ == "__main__":
    unittest.main()
