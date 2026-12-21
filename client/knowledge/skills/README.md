# skills/ — procedures

Procedures offered to every turn in a workspace their scope admits; the model
follows one when it fits the task. A skill is a Markdown file with optional
front matter:

```markdown
---
name: short-kebab-case-name
description: one line saying what it is for
scope: [project-name]       # required: the projects it serves, or [any]
version: 1
---

## Procedure

1. ...
```

`scope` names the registered projects a skill serves; `[any]` makes it generic
and must be written. A skill without one is offered nowhere. Skills are read
from the layers on every turn, so editing one is enough — there is no separate
registration step. A skill of a higher layer (base, project) replaces the one
of the same file name here.

A skill the model saves with your confirmation goes to the highest layer of
the session — the project's when there is one — or, when that layer cannot be
written (an image), to `skills/` of the state directory, which every layer
yields to.

This directory ships empty. A skill describes a particular codebase, build
system or standard, so it belongs with that material, in a `spearka-private`
tree, rather than with the platform.
