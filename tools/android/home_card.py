"""Package only the five user-supplied Girdenia Home resources, before signing."""
import json
import os
from pathlib import Path
import re
import zipfile

LIMITS = {"card.json": 4096, "icon.png": 65536, "upper.png": 524288,
          "scene.json": 2000000, "sound.wav": 800000}


def read_card(title, package, source_package=None):
    root = os.environ.get("GIRDENIA_CARDS")
    config = Path.home() / ".girdenia" / "cards-root.txt"
    if not root and not config.exists():
        return {}
    directory = Path(root or config.read_text(encoding="utf-8-sig").strip())
    if not directory.is_absolute():
        raise ValueError("GIRDENIA_CARDS must be an absolute directory")
    folder = directory / title / "girdenia"
    data = {}
    for name, limit in LIMITS.items():
        path = folder / name
        if not 0 < path.stat().st_size <= limit:
            raise ValueError("Invalid Girdenia resource size: " + name)
        data[name] = path.read_bytes()
    meta = json.loads(data["card.json"])
    if (meta.get("version") != 1 or not re.fullmatch("[0-9a-f]{16}", meta["id"])
            or not meta["title"] or meta["targetPackage"] != (source_package or package)):
        raise ValueError("Wrong Home card for " + package)
    if source_package and package != source_package:
        meta["targetPackage"] = package
        data["card.json"] = json.dumps(meta, ensure_ascii=False).encode("utf-8")
    scene = json.loads(data["scene.json"])
    if scene.get("format") != 2 or not scene.get("meshes") or not scene.get("tracks"):
        raise ValueError("Invalid Home scene")
    for name in ("icon.png", "upper.png"):
        img = data[name]
        if (not img.startswith(bytes.fromhex("89504e470d0a1a0a"))
                or not 0 < int.from_bytes(img[16:20], "big") <= 1200
                or not 0 < int.from_bytes(img[20:24], "big") <= 720):
            raise ValueError("Invalid Home image: " + name)
    if data["sound.wav"][:4] != b"RIFF" or data["sound.wav"][8:12] != b"WAVE":
        raise ValueError("Invalid Home sound")
    print("Girdenia Home:", title, meta["id"])
    return data


def add_card(apk, title, package, source_package=None):
    for name, content in read_card(title, package, source_package).items():
        path = "assets/girdenia/" + name
        if path in apk.namelist():
            raise ValueError("Duplicate asset: " + path)
        apk.writestr(path, content, compress_type=zipfile.ZIP_DEFLATED)


if __name__ == "__main__":
    import sys
    destination = Path(sys.argv[1]) / "girdenia"
    resources = read_card("AcornU", "io.github.reluxe")
    if resources:
        destination.mkdir(parents=True, exist_ok=True)
        for name, content in resources.items():
            (destination / name).write_bytes(content)
    elif destination.exists():
        raise ValueError("Stale Home assets. Clean staging or configure GIRDENIA_CARDS.")
