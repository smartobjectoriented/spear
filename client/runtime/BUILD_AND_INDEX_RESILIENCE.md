# Build diagnostics and history index resilience

- A status-preserving build wrapper (capture status, print log, exit with
  captured status) is a build, not an unrelated writer. Recognizing the
  shell exit builtin does not authorize extra file writes or change the
  execution mode.
- H6 reports unexecuted checks separately from compiler/test failures.
- A source registry can restore explicit corpus links to already registered
  targets missing from the baked federation, while preserving image paths,
  collection IDs and exclusions. /corpus add supports comma-separated
  relative --exclude paths; /reindex reports a nonzero indexer exit.
- History archive search is best effort. The raw JSONL archive is written
  first. Semantic index operations run in a separate process, serialized
  by an archive-specific lock, with a timeout. Native crashes or unavailable
  embeddings cannot kill the interactive session. An unavailable index is
  not reported as empty or as a successful deletion. No old index or raw
  archive is removed or rebuilt automatically. This does not repair a
  corrupt Chroma index or guarantee concurrent corpus-index operations.
