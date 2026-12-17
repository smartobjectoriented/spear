# rules.d/ — rules, concatenated into the system prompt

Every `*.md` here is injected verbatim, in file-name order, on every request.
Numeric prefixes give that order a meaning: `10-`, `20-`, `30-`. A rule of a
higher layer (base, project) replaces the one of the same file name here.

Because they are always present, they cost context on every request. Keep
them short, factual and about the trees they describe: conventions a reader
could not infer from the code, build invariants, the shape of the repository.
Anything a retrieval could find belongs in a skill or a corpus instead.

A rule may start with a `scope:` header (`global`, `corpus a b`, `family x`,
`path /dir`). An image carries only the rules whose scope admits one of its
corpora, or `global`.

`corpora/<name>.md` is the map of the corpus `<name>`, read only when that
corpus is the session's and the tree carries no map of its own.

`/rules` in a session lists the rules in effect and the file each comes from.
