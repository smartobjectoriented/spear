"""The project registry keeps the base's real corpus identities."""
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = pathlib.Path(__file__).resolve().parents[2]


class ProjectRegistryTests(unittest.TestCase):
    def test_base_registry_is_inherited_without_recopying_common_trees(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            script = root / "scripts/docker/stage-corpora.py"
            script.parent.mkdir(parents=True)
            shutil.copy2(REPO / "scripts/docker/stage-corpora.py", script)
            (root / "client").mkdir()
            (root / "docker").mkdir()
            tree = root / "source"
            tree.mkdir()
            (tree / "source.c").write_text("int example;")
            host = {"project": {"path": str(tree)}}
            image = {"project": {"path": "project", "collection": "p", "corpora": ["common", "unrelated"]},
                     "common": {"path": "wrong-host-path", "collection": "wrong"},
                     "unrelated": {"path": "unrelated", "collection": "u"}}
            base = {"common": {"path": "actual-base-path", "collection": "c"}}
            (root / "client/projects.json").write_text(json.dumps(host))
            registry = root / "docker/projects.docker.json"
            registry.write_text(json.dumps(image))
            parent = root / "base.json"
            parent.write_text(json.dumps(base))
            out = root / "out"
            subprocess.run([sys.executable, str(script), "--bake", "project",
                            "--restrict-registry", "--inherit-registry", str(parent), str(out)],
                           check=True)
            merged = json.loads(registry.read_text())
            self.assertEqual(merged["common"], base["common"])
            self.assertEqual(merged["project"]["corpora"], ["common"])
            self.assertNotIn("unrelated", merged)
            self.assertEqual((out / "project/source.c").read_text(), "int example;")
            self.assertFalse((out / "actual-base-path").exists())


if __name__ == "__main__":
    unittest.main()
