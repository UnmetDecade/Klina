"""Static distribution asset inventory: source, license, version and hash.

This is a read-only audit of the files Klina ships. It does not download
anything and does not decide that a license is valid for distribution; it
checks that every package carries the records the ledgers promise and that
each recorded hash matches the bytes on disk.
"""

import hashlib
import json
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
ASSETS = ROOT / "assistant" / "assets"
ALLOWED_LICENSES = {
    "CC0-1.0",
    "CC-BY-3.0",
    "CC-BY-4.0",
    "MIT",
    "Apache-2.0",
    "OFL-1.1",
}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


class StaticAssetLicenseTest(unittest.TestCase):
    def check_file_entry(self, package, entry):
        relative = entry.get("file")
        if not relative:
            return  # procedural icons have no file
        path = package / relative
        self.assertTrue(path.is_file(), "{}: missing {}".format(
            package.name, relative))
        self.assertEqual(path.stat().st_size, entry.get("bytes"),
                         "{}: size mismatch for {}".format(
                             package.name, relative))
        self.assertEqual(digest(path), entry.get("sha256"),
                         "{}: hash mismatch for {}".format(
                             package.name, relative))

    def test_every_static_package_has_source_license_version_and_hashes(self):
        ledger = (ASSETS / "ASSETS_LICENSES.md").read_text(encoding="utf-8")
        packages = []
        for directory in sorted((ASSETS / "models").iterdir()):
            manifest_path = directory / "manifest.json"
            if manifest_path.is_file():
                packages.append((directory, manifest_path))
        for directory in sorted((ASSETS / "textures").iterdir()):
            manifest_path = directory / "manifest.json"
            if manifest_path.is_file():
                packages.append((directory, manifest_path))
        icons = ASSETS / "icons"
        if (icons / "manifest.json").is_file():
            packages.append((icons, icons / "manifest.json"))

        self.assertTrue(packages)
        for package, manifest_path in packages:
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            relative = package.relative_to(ASSETS).as_posix()
            ledger_key = relative + "/" if relative != "icons" else "icons/"
            self.assertIn(ledger_key, ledger,
                          "package is missing from ASSETS_LICENSES.md")
            self.assertEqual(manifest.get("pack"), package.name)
            self.assertIn(manifest.get("license"), ALLOWED_LICENSES,
                          "{}: license is not allow-listed".format(relative))
            self.assertTrue(manifest.get("source"),
                            "{}: no source".format(relative))
            self.assertTrue(manifest.get("author"),
                            "{}: no author".format(relative))
            self.assertTrue(manifest.get("version"),
                            "{}: no version".format(relative))
            license_file = manifest.get("license_file")
            self.assertTrue(license_file,
                            "{}: no license_file".format(relative))
            self.assertTrue((package / license_file).is_file(),
                            "{}: license_file does not exist".format(
                                relative))
            entries = (manifest.get("models")
                       or manifest.get("textures")
                       or manifest.get("icons") or [])
            self.assertTrue(entries,
                            "{}: no declared files".format(relative))
            for entry in entries:
                self.check_file_entry(package, entry)

    def test_font_packages_record_license_source_and_atlas_hash(self):
        ledger = (ASSETS / "ASSETS_LICENSES.md").read_text(encoding="utf-8")
        for package in sorted((ASSETS / "fonts").iterdir()):
            if not package.is_dir():
                continue
            metrics_path = package / "metrics.json"
            self.assertTrue(metrics_path.is_file(),
                            "{}: missing metrics.json".format(package.name))
            metrics = json.loads(metrics_path.read_text(encoding="utf-8"))
            self.assertEqual(metrics.get("pack"), package.name)
            self.assertIn(metrics.get("license"), ALLOWED_LICENSES)
            self.assertIn("fonts/{}/".format(package.name), ledger,
                          "font pack is missing from ASSETS_LICENSES.md")
            self.assertTrue((package / "LICENSE.txt").is_file())
            sources = package / "SOURCES.md"
            self.assertTrue(sources.is_file())
            self.assertIn("https://", sources.read_text(encoding="utf-8"),
                          "{}: SOURCES.md has no upstream URL".format(
                              package.name))
            atlas = package / metrics.get("atlas", "atlas.png")
            self.assertTrue(atlas.is_file())
            self.assertEqual(digest(atlas), metrics.get("atlas_sha256"),
                             "{}: atlas hash mismatch".format(package.name))

    def test_license_scope_is_not_silently_widened(self):
        ledger = (ASSETS / "ASSETS_LICENSES.md").read_text(encoding="utf-8")
        # The existing policy is the authority. A future package may only use
        # a stricter reading, never quietly drop the explicit CC-BY-SA and
        # font-exception rules.
        self.assertIn("CC-BY-SA", ledger)
        self.assertIn("OFL-1.1", ledger)
        self.assertIn("字体", ledger)


if __name__ == "__main__":
    unittest.main()
