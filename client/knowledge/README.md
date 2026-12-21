# client/knowledge/ — what the harness knows that people write

Everything SPEARKA uses at request time that a person writes and commits lives
in one layout, found in three places:

| layer   | where                                                | carried by                  |
|---------|------------------------------------------------------|-----------------------------|
| harness | `<spearka checkout>/client/knowledge/` (this directory) | every install and image     |
| base    | `<dir>/spearka-private/client/knowledge/`              | a base image (`--private`)  |
| project | `<project root>/spearka-private/client/knowledge/`     | the project tree, its image |

Each layer has the same sub-directories, each with its own README:

- `rules.d/` — rules injected on every request; `rules.d/corpora/<name>.md`
  is the map of one corpus.
- `skills/` — procedures offered to a turn whose corpus their scope admits.
- `benches/` — acceptance benches a corpus names with `"bench"`.
- `rag/` — what retrieval is built from and can be committed:
  `projects.json` (the layer's corpus declarations) and `knowledge.sqlite3`
  (published workspace knowledge).
- `index/` — generated vector indexes; git-ignored, filled on a build host
  and in images.

## Precedence

harness < base < project. Everything adds up; a file of the same relative
name in a higher layer replaces the lower one (a rule, a corpus map, a skill,
a bench), and an entry of a higher layer's `rag/projects.json` replaces the
same-named entry of a lower one. The machine registry
(`~/.config/spearka/projects.json`) wins over every layer's declarations: the
layers only add corpora it does not name.

On a workstation, `spearka-chat` always reads the harness layer of its install
plus the project layer: the nearest `spearka-private/client/knowledge` above the
session's directory. No variable selects either. In an image the harness
layer is the assembled one, `/opt/spearka/client/knowledge`: harness and base
for a base image, plus the project for a project image; the project tree
mounted in the container is read as the project layer on top.

The generated data — history, learned rules, experience, the user's own
skills and knowledge store — stays in the state directory, and the machine's
corpus registry in the configuration directory. Neither is knowledge.

## This directory

Knowledge committed here is the harness's own: every install and every
image uses it, whatever spearka-private is added on top. Knowledge that
describes a particular organisation's code belongs in a `spearka-private`
tree instead — `spearka-init --base DIR` makes one anywhere, `spearka-init` one
in a project. Only `index/` is ignored by git. A file here that git does not
track is still used on this machine, but a base image carrying it is
labelled not redistributable.

The former `SPEARKA_RULES_DIR`, `SPEARKA_SKILLS_DIR`, `SPEARKA_BENCH_DIR`,
`SPEARKA_CONTENT_TREES` and `SPEARKA_PROJECT_TREES` are no longer read; `spearka-init
--refresh` moves a project's former layout here, and the manual's
"Knowledge layers" page says the rest.
