import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from sign_update import openssl, packages, release_keys, sign


TAG = "release-2.3.0"


class SignUpdateTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.key = self.new_key("key.pem")
        self.keys = self.root / "keys.txt"
        self.keys.write_text(f"# comment\n{self.public_key(self.new_key('spare.pem'))}\n{self.public_key(self.key)}\n", encoding="utf-8")
        for stem in ("jietuba_pp", "jietuba_lite"):
            for architecture in ("x64", "arm64"):
                (self.root / f"{stem}-{TAG}-{architecture}.zip").write_text(f"{stem} {architecture}")

    def new_key(self, name):
        openssl("genpkey", "-algorithm", "ed25519", "-out", self.root / name)
        return self.root / name

    def public_key(self, key):
        return openssl("pkey", "-in", key, "-pubout", "-outform", "DER")[-32:].hex()

    def test_every_package_is_listed_with_its_hash(self):
        listed = {package["name"]: package for package in packages(self.root, TAG)}
        self.assertEqual(len(listed), 4)
        package = listed[f"jietuba_lite-{TAG}-arm64.zip"]
        self.assertEqual((package["size"], package["sha256"]), (18, hashlib.sha256(b"jietuba_lite arm64").hexdigest()))

    def test_a_missing_package_or_odd_tag_stops_the_release(self):
        (self.root / f"jietuba_pp-{TAG}-x64.zip").unlink()
        with self.assertRaises(FileNotFoundError):
            packages(self.root, TAG)
        with self.assertRaises(ValueError):
            packages(self.root, "../release-2.3.0")

    def test_only_a_key_built_into_the_updater_signs(self):
        with self.assertRaises(ValueError):
            sign({"tag_name": TAG}, self.new_key("other.pem"), release_keys(self.keys))

    def test_the_manifest_file_carries_the_notes_and_a_valid_signature(self):
        release = self.root / "release.json"
        release.write_text(json.dumps({"name": "2.3.0", "body": "- 修复\r\n- \"引号\""}), encoding="utf-8")
        output = self.root / "jietuba-update.json"
        subprocess.run([sys.executable, Path(__file__).with_name("sign_update.py"), "--tag", TAG, "--assets", self.root, "--release", release,
                        "--key", self.key, "--keys", self.keys, "--output", output], check=True)
        envelope = json.loads(output.read_text(encoding="utf-8"))
        manifest = json.loads(envelope["payload"])
        self.assertEqual((manifest["tag_name"], manifest["title"], manifest["notes"]), (TAG, "2.3.0", "- 修复\r\n- \"引号\""))
        self.assertRegex(manifest["published_at"], r"^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\dZ$")
        (self.root / "payload").write_bytes(envelope["payload"].encode("utf-8"))
        (self.root / "signature").write_bytes(bytes.fromhex(envelope["signature"]))
        openssl("pkeyutl", "-verify", "-rawin", "-inkey", self.key, "-in", self.root / "payload", "-sigfile", self.root / "signature")


if __name__ == "__main__":
    unittest.main()
