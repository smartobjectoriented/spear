# rag/ — what retrieval is built from, committed

- `projects.json` — the corpus declarations of this layer, in the format of
  the corpus registry (`client/projects.example.json`). A relative `path` is
  resolved against the directory that holds the tree this layer belongs to:
  for `<project>/spearka-private/client/knowledge`, the project root, so
  `{"my-project": {"path": "."}}` declares the project itself. A higher
  layer's entry replaces a lower one's of the same name; the machine's
  registry (`~/.config/spearka/projects.json`) wins over all of them.
- `knowledge.sqlite3` — consolidated workspace knowledge, written by
  `spearka-knowledge-publish` and merged over an image's common knowledge: at
  build time for a base's, when a container starts for a project's.

An image carries neither file as such: its registry is generated from the
build host's, and its knowledge is merged into `/opt/spearka/common`.
