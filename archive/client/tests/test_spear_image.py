"""scripts/spear-image and env.sh: the operator's way in to the image scripts.

A fake `docker` on PATH records what it is asked, so nothing is built.
"""

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SPEAR_IMAGE = REPO / "scripts" / "spear-image"
VERSION = subprocess.run([str(REPO / "scripts" / "spearversion.sh")],
                         capture_output=True, text=True).stdout.strip()

FAKE_DOCKER = """#!/bin/bash
echo "docker $*" >> "$DOCKER_LOG"
case "$1 $2" in
    "image inspect")
        [ "$3" = "$EXPECTED_PRIVATE" ] || exit 1
        case "$*" in
            *redistributable*) echo false ;;
            *profile*) echo private ;;
        esac ;;
esac
exit 0
"""


class SpearImageTests(unittest.TestCase):

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        bin_dir = Path(self.temp.name) / "bin"
        bin_dir.mkdir()
        (bin_dir / "docker").write_text(FAKE_DOCKER)
        (bin_dir / "docker").chmod(0o755)
        self.log = Path(self.temp.name) / "docker.log"
        self.log.write_text("")
        self.env = dict(os.environ, PATH=f"{bin_dir}:{os.environ['PATH']}",
                        DOCKER_LOG=str(self.log),
                        EXPECTED_PRIVATE=f"spear:{VERSION}-private")

    def tearDown(self):
        self.temp.cleanup()

    def run_image(self, *args):
        return subprocess.run([str(SPEAR_IMAGE), *args], env=self.env,
                              capture_output=True, text=True, timeout=30)

    def test_help_names_every_action(self):
        out = self.run_image("--help").stdout

        for action in ("build", "list", "inspect", "run", "save", "load",
                       "push", "erase"):
            self.assertIn(f"spear-image {action}", out)

    def test_build_needs_a_profile(self):
        result = self.run_image("build")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("harness, base, project", result.stderr)
        self.assertIn("public, reds, private", result.stderr)

    def test_an_unknown_name_is_refused_not_guessed(self):
        result = self.run_image("erase", "engagement")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("neither a profile", result.stderr)

    def test_a_profile_names_the_tag_build_sh_gives(self):
        result = self.run_image("inspect", "private")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(f"spear:{VERSION}-private", result.stdout)
        self.assertIn("redistributable  false", result.stdout)

    def test_erase_removes_the_image_and_keeps_the_cache_unless_asked(self):
        self.run_image("erase", "private")
        log = self.log.read_text()
        self.assertIn(f"docker rmi -f spear:{VERSION}-private", log)
        self.assertNotIn("builder prune", log)

        self.run_image("erase", "private", "--cache")
        self.assertIn("docker builder prune -f", self.log.read_text())

    def test_the_tag_is_the_release_not_a_constant(self):
        """The tags said 1.0 while the release line was 0.2."""
        # A release candidate carries its suffix (release_process: -rc, -rcN).
        self.assertRegex(VERSION, r"^\d+\.\d+\.\d+(?:-rc\d*)?$")
        result = self.run_image("inspect", "private")
        self.assertIn(f"spear:{VERSION}-private", result.stdout)

    def test_a_missing_image_is_reported(self):
        result = self.run_image("run", "public")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(f"no such image: spear:{VERSION}-public", result.stderr)



class RegistryRefreshTests(unittest.TestCase):
    """Exercise the real CLI and push policy, without Docker or host config."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        scripts = root / "scripts"
        docker_scripts = scripts / "docker"
        docker_scripts.mkdir(parents=True)
        (root / "client").mkdir()
        self.cli = scripts / "spear-image"
        shutil.copy2(SPEAR_IMAGE, self.cli)
        shutil.copy2(REPO / "scripts/spearversion.sh", scripts / "spearversion.sh")
        (scripts / "common").mkdir()
        shutil.copy2(REPO / "scripts/common/image-project-config.sh",
                     scripts / "common/image-project-config.sh")
        shutil.copy2(REPO / "scripts/docker/push.sh", docker_scripts / "push.sh")
        builder = docker_scripts / "build-tiered.sh"
        builder.write_text('#!/bin/bash\necho "build $*" >> "$DOCKER_LOG"\n')
        builder.chmod(0o755)
        fake = root / "docker"
        fake.write_text("""#!/bin/bash
echo "docker $*" >> "$DOCKER_LOG"
case "$1 $2" in
    "image inspect")
        case "$3" in
            *"${MISSING_TIER:-no-missing-tier}"*) exit 1 ;;
        esac
        case "$*" in
            *redistributable*) echo false ;;
            *entity*) echo reds ;;
            *".Id"*) echo sha256:1234567890abcdef ;;
            *profile*)
                case "$3" in
                    *-base*) echo base ;;
                    *-project*) echo project ;;
                esac ;;
        esac ;;
    "pull "*)
        [ "${FAIL_PULL:-0}" = 0 ] || exit 12 ;;
    "push "*)
        [ "${FAIL_PUSH:-0}" = 0 ] || exit 13 ;;
esac
exit 0
""")
        fake.chmod(0o755)
        self.log = root / "docker.log"
        self.log.write_text("")
        self.registry = "registry.example:5000/spear"
        self.env = dict(os.environ, PATH=f"{root}:{os.environ['PATH']}",
                        DOCKER_LOG=str(self.log),
                        SPEAR_REGISTRY_IMAGE=self.registry,
                        SPEAR_REDS_REGISTRY="registry.example:5000")
        for key in ("MISSING_TIER", "FAIL_PULL", "FAIL_PUSH"):
            self.env.pop(key, None)
        self.version = subprocess.check_output(
            [str(scripts / "spearversion.sh")], text=True).strip()

    def run_image(self, *args, cwd=None):
        return subprocess.run([str(self.cli), *args], env=self.env, cwd=cwd,
                              capture_output=True, text=True, timeout=30)

    def test_publish_builds_once_and_pushes_both(self):
        result = self.run_image("publish")
        self.assertEqual(result.returncode, 0, result.stderr)
        log = self.log.read_text()
        self.assertEqual(log.count("build code "), 1)
        self.assertIn(f"build code --tag spear:{self.version}-base "
                      f"--tag spear:{self.version}-project", log)
        for tier in ("base", "project"):
            self.assertIn(f"docker push {self.registry}:{self.version}-{tier}", log)
        self.assertNotIn("docker save", log)

    def test_publish_one_tier(self):
        result = self.run_image("publish", "project")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(f"build code --tag spear:{self.version}-project", self.log.read_text())
        self.assertNotIn(f"docker push {self.registry}:{self.version}-base", self.log.read_text())

    def test_missing_tier_stops_before_build_or_push(self):
        self.env["MISSING_TIER"] = "-project"
        result = self.run_image("publish")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("no content or image", result.stderr)
        self.assertNotIn("build code", self.log.read_text())
        self.assertNotIn("docker push", self.log.read_text())

    def test_missing_registry_stops_before_build(self):
        self.env["SPEAR_REGISTRY_IMAGE"] = ""
        result = self.run_image("publish")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("SPEAR_REGISTRY_IMAGE", result.stderr)
        self.assertEqual(self.log.read_text(), "")

    def test_private_registry_policy_is_not_bypassed(self):
        self.env["SPEAR_REDS_REGISTRY"] = "other.example"
        result = self.run_image("publish")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Refusing to push", result.stderr)
        self.assertNotIn("docker push", self.log.read_text())

    def test_push_failure_stops_publication(self):
        self.env["FAIL_PUSH"] = "1"
        result = self.run_image("publish")
        self.assertNotEqual(result.returncode, 0)
        self.assertNotIn(f"docker push {self.registry}:{self.version}-project", self.log.read_text())

    def test_pull_refreshes_existing_local_tag(self):
        result = self.run_image("pull", "project")
        self.assertEqual(result.returncode, 0, result.stderr)
        log = self.log.read_text()
        ref = f"{self.registry}:{self.version}-project"
        self.assertIn(f"docker pull {ref}", log)
        self.assertIn(f"docker tag {ref} spear:{self.version}-project", log)

    def test_pull_failure_does_not_retag_or_fall_back(self):
        self.env["FAIL_PULL"] = "1"
        result = self.run_image("pull", "project")
        self.assertNotEqual(result.returncode, 0)
        self.assertNotIn("docker tag", self.log.read_text())
        self.assertNotIn("docker load", self.log.read_text())


class ProjectImageConfigTests(unittest.TestCase):
    """Use the real builder and a fake Docker/staging backend."""

    def setUp(self):
        RegistryRefreshTests.setUp(self)
        self.root = Path(self.temp.name)
        self.project = self.root / "work" / "opencn-ng"
        private = self.project / "spear-private"
        private.mkdir(parents=True)
        self.subdir = self.project / "src"
        self.subdir.mkdir()
        self.config = private / "local.conf"
        self.config.write_text(
            'export SPEAR_PROJECT_NAME=opencn-ng\n'
            'export SPEAR_BAKE=opencn-ng,opencn-ng-linux,opencn-usr\n'
            'export SPEAR_ENTITY=reds\n')
        app = self.root / "client"
        (app / "cli").mkdir()
        (app / "cli/rag_chat.py").touch()
        (app / "chromadb").mkdir()
        (app / "projects.json").write_text("{}")
        (app / "local.conf").write_text(
            'export SPEAR_COMMONS=common\n'
            'export SPEAR_BAKE=old-project\n'
            'export SPEAR_PROJECT_TREES=/old/project/spear-private\n'
            'export SPEAR_ENTITY=reds\n')
        for key in ("SPEAR_APP", "SPEAR_TAG", "SPEAR_PROJECT_NAME",
                    "SPEAR_FROM_BASE", "SPEAR_LICENSED", "SPEAR_STANDARDS_STORE",
                    "SPEAR_CONTENT_TREES", "SPEAR_INDEX_DIR"):
            self.env.pop(key, None)

    run_image = RegistryRefreshTests.run_image

    def real_builder(self):
        scripts = self.root / "scripts/docker"
        shutil.copy2(REPO / "scripts/docker/build-tiered.sh",
                     scripts / "build-tiered.sh")
        for name in ("gen-registry.py", "stage-content.py", "stage-index.py",
                     "stage-corpora.py", "stage-standards.py", "stage-knowledge.py"):
            p = scripts / name
            p.write_text('#!/bin/bash\necho "$(basename "$0") $*" >> "$DOCKER_LOG"\n')
            p.chmod(0o755)

    def test_project_build_uses_nearest_config_and_machine_commons(self):
        self.real_builder()
        result = self.run_image("build", "project", cwd=self.subdir)
        self.assertEqual(result.returncode, 0, result.stderr)
        log = self.log.read_text()
        self.assertIn(f"--tree {self.project}/spear-private", log)
        self.assertIn("stage-index.py --bake opencn-ng,opencn-ng-linux,opencn-usr", log)
        self.assertNotIn("stage-index.py --bake common,", log)
        self.assertIn("--inherit-registry", log)
        self.assertIn("--label spear.index.base=sha256:1234567890abcdef", log)
        self.assertIn(f"-t spear:{self.version}-project-opencn-ng-content", log)
        self.assertNotIn("old-project", log)

    def test_base_build_does_not_use_project_settings(self):
        self.real_builder()
        result = self.run_image("build", "base", cwd=self.project)
        self.assertEqual(result.returncode, 0, result.stderr)
        log = self.log.read_text()
        self.assertIn("--bake common", log)
        self.assertNotIn("opencn-ng", log)
        self.assertIn(f"-t spear:{self.version}-base-content", log)

    def test_project_build_flags_override_project_settings(self):
        self.real_builder()
        result = self.run_image("build", "project", "--bake", "other",
                                "--tag", "spear:custom", cwd=self.project)
        self.assertEqual(result.returncode, 0, result.stderr)
        log = self.log.read_text()
        self.assertIn("stage-index.py --bake other", log)
        self.assertIn("-t spear:custom-content", log)

    def test_named_project_pull(self):
        result = self.run_image("pull", "project", cwd=self.subdir)
        self.assertEqual(result.returncode, 0, result.stderr)
        ref = f"{self.registry}:{self.version}-project-opencn-ng"
        self.assertIn(f"docker tag {ref} spear:{self.version}-project-opencn-ng",
                      self.log.read_text())

    def test_named_project_publish_preserves_base_and_registry(self):
        with self.config.open("a") as f:
            f.write("export SPEAR_REGISTRY_IMAGE=other.example/spear\n"
                    "export SPEAR_REDS_REGISTRY=other.example\n")
        result = self.run_image("publish", cwd=self.project)
        self.assertEqual(result.returncode, 0, result.stderr)
        log = self.log.read_text()
        self.assertIn(f"build code --tag spear:{self.version}-base "
                      f"--tag spear:{self.version}-project-opencn-ng", log)
        self.assertIn(f"docker push {self.registry}:{self.version}-base", log)
        self.assertIn(f"docker push {self.registry}:{self.version}-project-opencn-ng", log)
        self.assertNotIn("other.example", log)

    def test_invalid_project_name_fails_before_docker(self):
        self.config.write_text("export SPEAR_PROJECT_NAME=bad/name\n")
        result = self.run_image("pull", "project", cwd=self.project)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("invalid SPEAR_PROJECT_NAME", result.stderr)
        self.assertEqual(self.log.read_text(), "")

    def test_unnamed_project_retains_existing_tag(self):
        self.config.write_text("export SPEAR_BAKE=opencn-ng\n")
        result = self.run_image("pull", "project", cwd=self.project)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(f"docker pull {self.registry}:{self.version}-project",
                      self.log.read_text())



class EnvShTests(unittest.TestCase):

    def shell(self, script, cwd):
        return subprocess.run(["sh", "-c", script], cwd=cwd,
                              capture_output=True, text=True, timeout=30)

    def test_it_puts_scripts_on_path_once(self):
        result = self.shell('. ./env.sh; . ./env.sh; echo "$PATH"; '
                            'echo "$SPEAR_ROOT_DIR"', REPO)
        path, root = result.stdout.splitlines()
        self.assertEqual(path.split(":").count(f"{REPO}/scripts"), 1)
        self.assertNotIn(f"{REPO}/scripts/docker", path.split(":"))
        self.assertEqual(root, str(REPO))

    def test_it_refuses_to_be_sourced_from_elsewhere(self):
        result = self.shell(f". {REPO}/env.sh", "/")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("root", result.stderr)


if __name__ == "__main__":
    unittest.main()
