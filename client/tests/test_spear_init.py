"""Project launch files are distributable without a SPEAR checkout."""
import os
import pathlib
import shutil
import subprocess
import tempfile
import unittest

REPO = pathlib.Path(__file__).resolve().parents[2]


class SpearInitTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = pathlib.Path(self.tmp.name)
        self.repo = self.root / "maintainer"
        self.project = self.root / "OpenCN project"
        self.project.mkdir()
        self.private = self.project / "spear-private"
        for name in ("scripts/spear-init", "scripts/spearversion.sh",
                     "scripts/common/image-project-config.sh", "scripts/docker/project-env.sh",
                     "scripts/docker/spear", "client/cli/network_watch.py"):
            target = self.repo / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(REPO / name, target)
        (self.repo / "client/local.conf").write_text(
            "export SPEAR_REGISTRY_IMAGE=registry.example/spear\n"
            "export ANTHROPIC_API_KEY=do-not-copy-this\n")
        self.version = subprocess.check_output([str(self.repo / "scripts/spearversion.sh")], text=True).strip()
        self.env = dict(os.environ, HOME=str(self.root / "home"),
                        XDG_CONFIG_HOME=str(self.root / "config"), SPEAR_SOURCE="none")
        for key in ("SPEAR_PROJECT_NAME", "SPEAR_PROJECT_BIN", "SPEAR_IMAGE", "SPEAR_BAKE"):
            self.env.pop(key, None)

    def init(self, *args):
        return subprocess.run([str(self.repo / "scripts/spear-init"), *args],
                              cwd=self.project, env=self.env, capture_output=True, text=True)

    def test_initialise_preserve_refresh_and_standalone_pull(self):
        r = self.init("--bake", "opencn-ng,opencn-usr", "--name", "opencn-ng")
        self.assertEqual(r.returncode, 0, r.stderr)
        config = self.private / "local.conf"
        original = config.read_bytes()
        self.assertEqual(subprocess.check_output(["bash", "-c", '. "$1"; printf "%s" "$SPEAR_BAKE"', "bash", str(config)], text=True), "opencn-ng,opencn-usr")
        rule = self.private / "rules.d/keep.md"
        rule.write_text("preserve")
        self.assertEqual(self.init().returncode, 0)
        self.assertEqual(config.read_bytes(), original)
        self.assertEqual(rule.read_text(), "preserve")
        self.assertNotIn("do-not-copy-this", (self.private / "image.env").read_text())
        self.assertTrue(os.access(self.private / "scripts/spear", os.X_OK))
        self.assertTrue((self.private / "scripts/network_watch.py").is_file())
        # A copied launcher remains usable with no maintainer tree.
        shutil.rmtree(self.repo)
        bin_dir = self.root / "bin"
        bin_dir.mkdir()
        log = self.root / "docker.log"
        fake = bin_dir / "docker"
        fake.write_text('#!/bin/sh\nprintf "%s\\n" "$*" >> "$DOCKER_LOG"\n'
                        'if [ "$1" = run ]; then echo "opencn-ng opencn/opencn-ng"; fi\n')
        fake.chmod(0o755)
        env = dict(self.env, PATH=f"{bin_dir}:{self.env['PATH']}", DOCKER_LOG=str(log))
        r = subprocess.run(["sh", "-c",
                            '. spear-private/env.sh; . spear-private/env.sh; '
                            'command -v spear; spear --pull --list'],
                           cwd=self.project, env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn(str(self.private / "scripts/spear"), r.stdout)
        self.assertIn("opencn-ng", r.stdout)
        self.assertIn(f"pull registry.example/spear:{self.version}-project-opencn-ng", log.read_text())
        self.assertIn(f"tag registry.example/spear:{self.version}-project-opencn-ng "
                      f"spear:{self.version}-project-opencn-ng", log.read_text())

    def test_refresh_preserves_configuration_and_requires_explicit_overwrite(self):
        self.assertEqual(self.init("--bake", "opencn-ng").returncode, 0)
        launcher = self.private / "scripts/spear"
        launcher.write_text("# custom launcher\n")
        original = (self.private / "local.conf").read_bytes()
        self.assertNotEqual(self.init().returncode, 0)
        self.assertEqual(launcher.read_text(), "# custom launcher\n")
        self.assertEqual(self.init("--refresh").returncode, 0)
        self.assertEqual((self.private / "local.conf").read_bytes(), original)
        self.assertEqual(launcher.read_bytes(), (self.repo / "scripts/docker/spear").read_bytes())

    def test_refresh_migrates_flat_layout_without_touching_project_content(self):
        self.assertEqual(self.init("--bake", "opencn-ng").returncode, 0)
        config = (self.private / "local.conf").read_bytes()
        for name in ("spear", "network_watch.py"):
            (self.private / "scripts" / name).rename(self.private / name)
        (self.private / "custom-check.sh").write_text("project-specific")
        self.assertNotEqual(self.init().returncode, 0)
        self.assertTrue((self.private / "spear").exists())
        result = self.init("--refresh")
        self.assertEqual(result.returncode, 0, result.stderr)
        for name in ("spear", "network_watch.py"):
            self.assertFalse((self.private / name).exists())
            self.assertTrue((self.private / "scripts" / name).is_file())
        self.assertEqual((self.private / "local.conf").read_bytes(), config)
        self.assertEqual((self.private / "custom-check.sh").read_text(), "project-specific")
        result = subprocess.run(["sh", "-c",
                                 '. spear-private/env.sh; command -v spear'],
                                cwd=self.project, env=self.env, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), str(self.private / "scripts/spear"))
        self.assertEqual(self.init("--refresh").returncode, 0)

    def test_conflicting_legacy_file_is_not_deleted(self):
        self.assertEqual(self.init("--bake", "opencn-ng").returncode, 0)
        legacy = self.private / "spear"
        legacy.write_text("custom legacy launcher")
        self.assertNotEqual(self.init("--refresh").returncode, 0)
        self.assertEqual(legacy.read_text(), "custom legacy launcher")

    def test_standalone_base_kit_needs_no_source_checkout(self):
        (self.repo / "client/local.conf").unlink()
        (self.repo / ".bootstrap-kit").write_text("standalone")
        image = "registry.example/spear:0.4.0-base"
        self.assertNotEqual(self.init().returncode, 0)
        self.assertFalse(self.private.exists())
        result = self.init("--image", image)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.private / "image.env").read_text(),
                         f"SPEAR_PROJECT_LOCAL_IMAGE={image}\n"
                         f"SPEAR_PROJECT_REGISTRY_IMAGE={image}\n")
        self.assertIn("export SPEAR_BAKE=", (self.private / "local.conf").read_text())
        self.assertTrue((self.private / "scripts/spear").is_file())
        self.assertTrue((self.private / "rules.d").is_dir())
        self.assertTrue((self.private / "skills").is_dir())
        self.assertTrue((self.private / "benches").is_dir())
        shutil.rmtree(self.repo)
        bin_dir = self.root / "bin"
        bin_dir.mkdir()
        log = self.root / "docker.log"
        fake = bin_dir / "docker"
        fake.write_text('#!/bin/sh\nprintf "%s\\n" "$*" >> "$DOCKER_LOG"\n')
        fake.chmod(0o755)
        env = dict(self.env, PATH=f"{bin_dir}:{self.env['PATH']}", DOCKER_LOG=str(log))
        result = subprocess.run(["sh", "-c", ". spear-private/env.sh; spear --pull --list"],
                                cwd=self.project, env=env, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(f"pull {image}", log.read_text())
        self.assertNotIn("tag ", log.read_text())
        # A new project is not in the image's registry. Starting from a
        # subdirectory must still mount the entire project and expose its
        # private resource overlay.
        subdir = self.project / "src"
        subdir.mkdir()
        env.update(SPEAR_API_BASE="http://127.0.0.1:8082/v1",
                   SPEAR_STATE_DIR=str(self.root / "state"))
        result = subprocess.run(["sh", "-c", ". ../spear-private/env.sh; spear"],
                                cwd=subdir, env=env, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        calls = log.read_text()
        self.assertIn(f"-v {self.project}:{self.project}", calls)
        self.assertIn(f"-w {subdir}", calls)
        self.assertIn(f"SPEAR_LAUNCH_ROOT={self.project}", calls)
        self.assertIn(f"SPEAR_PROJECT_PRIVATE={self.private}", calls)


if __name__ == "__main__":
    unittest.main()
