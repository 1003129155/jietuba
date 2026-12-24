"""Write the signed manifest the updater installs releases from (rust_libs/updater/src/manifest.rs)."""

import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile


KEYS = Path(__file__).resolve().parent.parent / "rust_libs" / "updater" / "release_keys.txt"


def openssl(*arguments):
    return subprocess.run(["openssl", *map(str, arguments)], check=True, stdout=subprocess.PIPE).stdout


def release_keys(path):
    lines = (line.strip() for line in path.read_text(encoding="utf-8").splitlines())
    return [line for line in lines if line and not line.startswith("#")]


def packages(assets, tag):
    if not re.fullmatch(r"release-[0-9]+\.[0-9]+\.[0-9]+", tag):
        raise ValueError(f"Unexpected tag {tag}")
    result = []
    for stem in ("jietuba_pp", "jietuba_lite"):
        for architecture in ("x64", "arm64"):
            package = assets / f"{stem}-{tag}-{architecture}.zip"
            with package.open("rb") as stream:
                digest = hashlib.file_digest(stream, "sha256").hexdigest()
            result.append({"name": package.name, "size": package.stat().st_size, "sha256": digest})
    return result


def sign(manifest, key, keys):
    # The raw public key is the end of its DER form.
    if openssl("pkey", "-in", key, "-pubout", "-outform", "DER")[-32:].hex() not in keys:
        raise ValueError("The signing key does not belong to any key in release_keys.txt")
    payload = json.dumps(manifest, ensure_ascii=False)
    with tempfile.TemporaryDirectory() as folder:
        file = Path(folder) / "payload"
        file.write_bytes(payload.encode("utf-8"))
        signature = openssl("pkeyutl", "-sign", "-rawin", "-inkey", key, "-in", file)
    return json.dumps({"payload": payload, "signature": signature.hex()}, ensure_ascii=False)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--tag", required=True)
    parser.add_argument("--assets", type=Path, required=True)
    parser.add_argument("--release", type=Path, required=True, help="output of gh release view --json name,body")
    parser.add_argument("--key", type=Path, required=True)
    parser.add_argument("--keys", type=Path, default=KEYS)
    parser.add_argument("--output", type=Path, required=True)
    options = parser.parse_args()
    release = json.loads(options.release.read_text(encoding="utf-8"))
    manifest = {
        "tag_name": options.tag,
        "title": release["name"] or options.tag,
        "notes": release["body"],
        "published_at": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "packages": packages(options.assets, options.tag),
    }
    options.output.write_text(sign(manifest, options.key, release_keys(options.keys)), encoding="utf-8")


if __name__ == "__main__":
    main()
