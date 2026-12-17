"""Check the installed tools with a known v10 file, then package the game."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

# Last packet from ghxs_playback.packets for make_chart("smoke", NOTES).
# This test needs only the Python standard library on each target.
NOTES = [[100, 1, 0], [100, 1, 0], [110, 2, 0], [150, 3, 0]]
PACKET = bytes.fromhex(
    "474858530a3ed0e3b1a188f2d953884f0a7c3067c7ce86ad8c876f562de54eda"
    "26b42406be8528b52ffd243ce1010028b52ffd242f79010015808a736d6f6b65"
    "2299313230af319b348781857d8904015404440333987501c90115510102030000"
    "0000030000904b73dcdb50ce47d4"
)


def package(platform):
    version = "2.8.0"
    windows = platform.startswith("windows-")
    suffix = ".exe" if windows else ""
    build = Path("build/ghx")
    binaries = build / "Release" if windows else build
    game = Path("dist/GodsHand-GHX")
    subprocess.run(["cmake", "--install", build, "--config", "Release",
                    "--prefix", game, "--component", "game"], check=True)
    (game / "mods").mkdir(exist_ok=True)
    if not (game / ("godshand" + suffix)).is_file():
        raise RuntimeError("installed game missing")
    for tool in ("ghx-pages", "ghx-edit", "ghx-paged-play", "ghx-graphical-play"):
        shutil.copy2(binaries / (tool + suffix), game)
    shutil.copy2("docs/wiki/GHX.md", game)
    with tempfile.TemporaryDirectory() as tmp:
        source, export = Path(tmp) / "smoke.ghxs", Path(tmp) / "out.json"
        source.write_bytes(PACKET)
        result = subprocess.check_output([game / ("ghx-paged-play" + suffix), source, "--max-notes", "4",
                                          "--page-records", "2", "--stream-events", "--event-digest"], timeout=60)
        stats = json.loads(result)
        if any(int(stats[key]) != len(NOTES) for key in ("verified_notes", "loaded_notes", "judged", "individual_events")):
            raise RuntimeError(stats)
        subprocess.run([game / ("ghx-edit" + suffix), source, "export-json", export], check=True, timeout=60)
        if json.loads(export.read_bytes())["song"]["notes"][0]["sectionNotes"] != NOTES or source.read_bytes() != PACKET:
            raise RuntimeError("GHXS playback or read-only export changed the chart")
    name = f"GodsHand-{version}-GHX-{platform}"
    folder = Path("packages")
    folder.mkdir(exist_ok=True)
    archive = Path(shutil.make_archive(str(folder / name), "zip" if windows else "gztar", game.parent, game.name))
    checksum = hashlib.sha256()
    with archive.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            checksum.update(chunk)
    print(archive.name, checksum.hexdigest())
    (folder / (archive.name + ".sha256")).write_text(f"{checksum.hexdigest()}  {archive.name}\n", encoding="ascii")


if __name__ == "__main__":
    package(sys.argv[1])
