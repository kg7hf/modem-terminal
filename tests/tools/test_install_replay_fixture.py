# Copyright (C) 2026 Paul R. Decker
# SPDX-License-Identifier: GPL-3.0-or-later
import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("installer", ROOT / "tools/install_replay_fixture.py")
installer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(installer)


class FixtureInstallTests(unittest.TestCase):
    def sample(self, root, name="fixture/ion2g-call.wav"):
        archive = root / "input.zip"
        with zipfile.ZipFile(archive, "w") as output:
            output.writestr(name, b"test input")
        content = archive.read_bytes()
        return archive, {"package": "fixture", "archive_size": len(content),
                         "archive_sha256": hashlib.sha256(content).hexdigest(),
                         "members": {name: {"size": 10, "sha256": hashlib.sha256(b"test input").hexdigest()}}}

    def test_exact_input_and_no_overwrite(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); archive, manifest = self.sample(root)
            result = installer.install(archive, root / "out", manifest)
            self.assertEqual(result.read_bytes(), b"test input")
            with self.assertRaisesRegex(ValueError, "new output"):
                installer.install(archive, root / "out", manifest)
            self.assertEqual(result.read_bytes(), b"test input")

    def test_corrupt_or_extra_members_create_nothing(self):
        for defect in ("hash", "member"):
            with self.subTest(defect=defect), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp); archive, manifest = self.sample(root)
                if defect == "hash": manifest["archive_sha256"] = "0" * 64
                else: manifest["members"]["unexpected"] = {}
                with self.assertRaises(ValueError): installer.install(archive, root / "out", manifest)
                self.assertFalse((root / "out").exists())

    def test_traversal_refused_even_with_matching_digest(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); archive, manifest = self.sample(root, "../escape")
            with self.assertRaisesRegex(ValueError, "Unsafe"):
                installer.install(archive, root / "out", manifest)
            self.assertFalse((root / "out").exists())


if __name__ == "__main__":
    unittest.main()
