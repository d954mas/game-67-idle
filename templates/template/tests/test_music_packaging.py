"""Check built container boundaries and codec-neutral music IDs."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import struct
import subprocess
import tempfile


def entries(path):
    data = path.read_bytes()
    magic, _, version, count = struct.unpack_from("<4sIHH", data)
    assert magic == b"NPAK" and version == 5
    return [(entry[0], data[entry[1]:entry[1] + entry[2]]) for i in range(count)
            for entry in [struct.unpack_from("<QIIHBB", data, 12 + i * 20)]]


def run(builder):
    with tempfile.TemporaryDirectory(prefix="music-pack-") as directory:
        root = Path(directory)
        pack, headers = root / "packs", root / "headers"
        silent = root / "silent"
        for folder in (pack, headers, silent):
            folder.mkdir()
        source = root / "assets/audio/music"
        (source / "quiet place").mkdir(parents=True)
        fixtures = {"a.mp3": b"short encoded fixture", "quiet place/theme.mp3": b"different encoded fixture"}
        for name, payload in fixtures.items():
            (source / name).write_bytes(payload)
        # Each run packs the whole game, so the build without music goes alongside.
        commands = ([str(builder), str(silent), str(silent)],
                    [str(builder), str(pack), str(headers), *["assets/audio/music/" + name for name in fixtures]])
        with ThreadPoolExecutor() as pool:
            list(pool.map(lambda command: subprocess.run(command, cwd=root, check=True, capture_output=True), commands))
        assert (silent / "game.ntpack").exists() and not (silent / "music.ntpack").exists()
        core = entries(pack / "game.ntpack")
        music = entries(pack / "music.ntpack")
        assert len(music) == len(fixtures)
        assert not {entry[0] for entry in core} & {entry[0] for entry in music}
        header = (headers / "music.h").read_text()
        for name, payload in fixtures.items():
            assert f"audio/music/{name[:-4]} */" in header
            assert any(blob.endswith(payload) for _, blob in music)
            assert not any(blob.endswith(payload) for _, blob in core)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(__doc__)
    parser.add_argument("--builder", required=True, type=Path)
    run(parser.parse_args().builder.resolve())
