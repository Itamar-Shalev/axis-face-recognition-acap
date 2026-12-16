"""Build input pins and complete browser bundle for 0.4.1."""
import hashlib
from html.parser import HTMLParser
import io
import json
from pathlib import Path
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import build


class Assets(HTMLParser):
    def __init__(self):
        super().__init__()
        self.paths = []

    def handle_starttag(self, tag, attrs):
        values = dict(attrs)
        if tag == "script" and "src" in values:
            self.paths.append(values["src"])
        elif tag == "link" and values.get("rel") == "stylesheet":
            self.paths.append(values["href"])


class BuildV4Tests(unittest.TestCase):
    def test_public_asset_allowlist(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build.prepare_context(root, "aBcD123456", {})
            app = root / "app"
            parser = Assets()
            parser.feed((app / "html/index.html").read_text(encoding="utf-8"))
            self.assertTrue(parser.paths)
            self.assertEqual(parser.paths[-1], "app.js")
            self.assertEqual(set(parser.paths) | {"index.html"},
                             {p.name for p in (app / "html").iterdir()})
            for name in parser.paths:
                self.assertEqual((app / "html" / name).read_bytes(), (ROOT / "app/html" / name).read_bytes())
            self.assertFalse((app / "model/yunet_int8.tflite").exists())

    def test_only_pinned_predecessor_may_supply_model(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            archive = root / "fixture.eap"
            model = b"fixture TFL3"
            model_hash = hashlib.sha256(model).hexdigest()
            contract = json.dumps({"backend": "a9-dlpu-tflite", "model_sha256": model_hash}).encode()
            with tarfile.open(archive, "w:gz") as writer:
                for path, data in [("model/yunet_int8.tflite", model), ("model/yunet_runtime.json", contract),
                                   ("localdata/gallery.json", b"fixture"), ("html/app.js", b"fixture")]:
                    member = tarfile.TarInfo(path)
                    member.size = len(data)
                    writer.addfile(member, io.BytesIO(data))
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                build.prior_detector(archive)
            with patch.multiple(build, BASE_EAP_SHA256=hashlib.sha256(archive.read_bytes()).hexdigest(),
                                BASE_MODEL_SHA256=model_hash,
                                BASE_CONTRACT_SHA256=hashlib.sha256(contract).hexdigest()):
                output = root / "stage"
                build.prepare_context(output, "aBcD123456", {}, prior_eap=archive)
                self.assertEqual((output / "app/model/yunet_int8.tflite").read_bytes(), model)
                self.assertFalse((output / "app/localdata").exists())
                self.assertEqual((output / "app/html/app.js").read_bytes(), (ROOT / "app/html/app.js").read_bytes())
                with patch.object(build, "BASE_CONTRACT_SHA256", "0" * 64), self.assertRaises(ValueError):
                    build.prior_detector(archive)
