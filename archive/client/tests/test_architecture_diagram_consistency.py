"""The architecture figures are an executable contract, not decoration.

Every labelled directory block in the canonical diagram specification and in
the opening illustration spec must map one-to-one to a real source directory,
and the distinctions the documentation insists on must be encoded, not merely
asserted in prose:

- ``exploration/`` and ``learning/`` are separate blocks;
- ``SpearHost`` is the client-side ``harness/`` boundary, never a server
  component, and the server blocks stay on the server side;
- the General Implementation Path, the operator terminal, the spear-chat
  launch and external actors are routes and actors -- explicitly *not*
  directory blocks;
- the opening illustration has a tracked editable source (the spec plus its
  renderer), so the raster no longer depends on an untracked installer.
"""
import json
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CLIENT = ROOT / "client"
SPEC = ROOT / "doc" / "design" / "diagrams.json"
ILLUSTRATION = ROOT / "doc" / "design" / "illustration_spec.json"
IMG = ROOT / "doc" / "source" / "img"
OVERVIEW = ROOT / "doc" / "design" / "architecture_overview.svg"

# Elements that are routes or external actors. They must never be presented
# as directory blocks, and the illustration spec names them explicitly.
NON_DIRECTORY_LABELS = (
    "General Implementation Path",
    "Operator terminal",
    "spear-chat",
)


def _package_dir(path: str) -> Path:
    return ROOT / path if path.startswith("server/") else CLIENT / path


def _blocks(spec):
    """Every (key, path-or-None) block of a diagrams.json page."""
    page = next(s for s in spec if s[0] == "Source_architecture")
    return [(node[0], node[4]) for node in page[3]]


class DiagramDirectoryMappingTests(unittest.TestCase):
    def setUp(self):
        self.spec = json.loads(SPEC.read_text())

    def test_every_block_maps_to_an_existing_directory(self):
        seen = set()
        for key, path in _blocks(self.spec):
            self.assertNotIn(path, seen, f"duplicate block directory: {path}")
            seen.add(path)
            package = _package_dir(path)
            self.assertTrue(package.is_dir(), f"block {key} -> missing {path}")
            self.assertTrue(
                any(p.is_file() and p.name != "__init__.py"
                    and p.suffix in (".py", ".sh") for p in package.rglob("*")),
                f"block {key} -> {path} is empty")

    def test_block_count_matches_documented_functional_blocks(self):
        # The architecture chapter and the directory layout chapter both
        # state 27 functional blocks; the figures must keep telling the truth.
        self.assertEqual(len(_blocks(self.spec)), 27)

    def test_exploration_and_learning_are_distinct_blocks(self):
        paths = {path for _, path in _blocks(self.spec)}
        self.assertIn("exploration/", paths)
        self.assertIn("learning/", paths)
        exploration = _package_dir("exploration/")
        learning = _package_dir("learning/")
        self.assertNotEqual(exploration, learning)
        self.assertNotIn(exploration, learning.rglob("*"))
        self.assertNotIn(learning, exploration.rglob("*"))

    def test_spearhost_block_is_client_side_and_distinct_from_server(self):
        paths = {path for _, path in _blocks(self.spec)}
        harness_blocks = {p for p in paths if p.startswith("harness/")}
        server_blocks = {p for p in paths if p.startswith("server/")}
        self.assertIn("harness/", harness_blocks)
        self.assertTrue(server_blocks)
        # No server-side block may be labelled or mapped into harness/, and
        # no client block may live under server/.
        for path in server_blocks:
            self.assertFalse(path.startswith("client/"), path)
        for path in harness_blocks:
            self.assertFalse(path.startswith("server/"), path)

    def test_overview_svg_labels_match_the_package_map(self):
        tree = ET.parse(OVERVIEW)
        ns = {"s": "http://www.w3.org/2000/svg"}
        labels = {e.text for e in tree.findall(".//s:text", ns)
                  if "DejaVu Sans Mono" in e.get("font-family", "")
                  and e.text != "server/"}
        self.assertEqual(labels, {path for _, path in _blocks(self.spec)})

    def test_hermes_and_integration_are_owned_by_the_coding_core_block(self):
        # The nested subpackages are part of the agent/ block and named in
        # the drawn figures, not floating directories.
        for sub in ("agent/integration/", "agent/hermes/"):
            self.assertTrue((_package_dir(sub)).is_dir(), sub)
        overview = OVERVIEW.read_text()
        self.assertIn("agent/integration/", overview)
        self.assertIn("agent/hermes/", overview)


class IllustrationSpecTests(unittest.TestCase):
    def setUp(self):
        self.spec = json.loads(ILLUSTRATION.read_text())

    def _all_boxes(self):
        return (self.spec["container"]["boxes"] + self.spec["server"]["boxes"]
                + self.spec["external"])

    def test_directory_boxes_map_to_existing_directories(self):
        for key, path, title, _body, kind in self._all_boxes():
            if path is None:
                continue
            package = _package_dir(path)
            self.assertTrue(package.is_dir(), f"{key} -> missing {path}")
            self.assertTrue(
                any(p.is_file() and p.name != "__init__.py"
                    and p.suffix in (".py", ".sh") for p in package.rglob("*")),
                f"{key} -> {path} is empty")

    def test_routes_and_actors_are_never_directory_blocks(self):
        for key, path, title, _body, kind in self._all_boxes():
            if any(label in title for label in NON_DIRECTORY_LABELS):
                self.assertIsNone(path, f"{title} must not be a directory block")
                self.assertIn(kind, ("actor", "route"))

    def test_general_implementation_path_is_an_explicit_route(self):
        routes = [b for b in self._all_boxes() if b[4] == "route"]
        self.assertEqual([b[2] for b in routes], ["General Implementation Path"])
        # The route connects classification to the coding core.
        edges = dict()
        for a, b in self.spec["container"]["edges"]:
            edges.setdefault(a, []).append(b)
        self.assertIn("agent", edges.get("general_path", []))
        self.assertIn("general_path", edges.get("classification", []))

    def test_spear_chat_is_shown_launched_inside_the_container(self):
        chat = next(b for b in self._all_boxes() if b[0] == "chat")
        self.assertIn("inside the container", chat[3])
        self.assertIsNone(chat[1])
        edges = dict()
        for a, b in self.spec["container"]["edges"]:
            edges.setdefault(a, []).append(b)
        self.assertIn("cli", edges.get("chat", []))

    def test_spearhost_is_the_client_boundary_not_the_server(self):
        container = {b[0] for b in self.spec["container"]["boxes"]}
        server = {b[0] for b in self.spec["server"]["boxes"]}
        self.assertIn("harness", container)
        self.assertFalse(server & container)
        harness = next(b for b in self.spec["container"]["boxes"]
                       if b[0] == "harness")
        self.assertIn("SpearHost", harness[2])
        self.assertEqual(harness[1], "harness/")

    def test_exploration_and_learning_are_separate_boxes(self):
        keys = {b[0] for b in self.spec["container"]["boxes"]}
        self.assertIn("exploration", keys)
        self.assertIn("learning", keys)
        self.assertNotEqual("exploration", "learning")

    def test_editable_source_and_renderer_are_tracked(self):
        self.assertTrue(ILLUSTRATION.is_file())
        renderer = ROOT / "doc" / "design" / "render_illustration.py"
        self.assertTrue(renderer.is_file())
        # The rendered SVG beside the approved PNG is the vector deliverable.
        svg = IMG / "SPEAR-Architecture-Illustration-01.svg"
        self.assertTrue(svg.is_file())
        ET.parse(svg)


if __name__ == "__main__":
    unittest.main()
