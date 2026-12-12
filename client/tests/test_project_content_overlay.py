"""Project resource overlay must preserve common resources and source trees."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[2] / "docker/project-content.sh"


class ProjectContentTests(unittest.TestCase):
    def test_merge_preserves_base_and_project(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            base, project = root / "base", root / "private"
            for parent in (base, project):
                for name in ("rules.d", "skills", "benches"):
                    (parent / name).mkdir(parents=True)
            (base / "rules.d/common.md").write_text("common")
            (base / "rules.d/shared.md").write_text("base")
            (project / "rules.d/shared.md").write_text("project")
            (project / "skills/local.md").write_text("skill")
            env = dict(os.environ, APP=str(base), SPEAR_PROJECT_PRIVATE=str(project))
            for key in ("SPEAR_RULES_DIR", "SPEAR_SKILLS_DIR", "SPEAR_BENCH_DIR"):
                env.pop(key, None)
            result = subprocess.run(["bash", "-ec",
                '. "$1"; printf "%s\n" "$SPEAR_RULES_DIR" "$SPEAR_SKILLS_DIR"',
                "bash", str(SCRIPT)], env=env, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            rules, skills = map(Path, result.stdout.splitlines())
            try:
                self.assertEqual((rules / "common.md").read_text(), "common")
                self.assertEqual((rules / "shared.md").read_text(), "project")
                self.assertEqual((skills / "local.md").read_text(), "skill")
                self.assertEqual((base / "rules.d/shared.md").read_text(), "base")
                self.assertEqual((project / "rules.d/shared.md").read_text(), "project")
            finally:
                shutil.rmtree(rules.parent)


if __name__ == "__main__":
    unittest.main()
