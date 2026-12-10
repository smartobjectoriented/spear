"""Isolate native Chroma history-index operations from the chat process.

The JSONL archive remains authoritative. Serialize history-index operations
across fresh workers; a native crash cannot terminate the interactive session.
"""
import fcntl
import hashlib
import json
import os
import re
import sys

ARCHIVE_COLLECTION = "edgem_archive"


def archive_index(db, rec, project):
    """Embed one archive record for search_history (incremental)."""
    content = (rec.get("content") or "")[:1500]

    if len(content) < 40:
        return

    coll = db.get_or_create_collection(
        name=ARCHIVE_COLLECTION, metadata={"hnsw:space": "cosine"})
    rid = hashlib.md5((rec.get("ts", "") + content[:80]).encode()).hexdigest()[:16]
    coll.upsert(ids=[rid], documents=[content],
                metadatas=[{"ts": rec.get("ts", ""),
                            "role": rec.get("role", ""),
                            "project": project}])


def archive_forget(db, pattern):
    """Remove archive-search entries whose text matches `pattern` (regex,
    case-insensitive). Prunes the SEARCH INDEX only — the append-only
    history-archive.jsonl trace on disk is never touched."""

    if not any(c.name == ARCHIVE_COLLECTION for c in db.list_collections()):
        return "(history index empty)"
    coll = db.get_collection(ARCHIVE_COLLECTION)

    got = coll.get(include=["documents"])
    rx = re.compile(pattern, re.I)
    victims = [i for i, d in zip(got["ids"], got["documents"]) if rx.search(d or "")]

    if victims:
        coll.delete(ids=victims)

    return f"removed {len(victims)} entries (index now {coll.count()})"


def archive_search(db, query, n=5):
    if not any(c.name == ARCHIVE_COLLECTION for c in db.list_collections()):
        return "(history index empty)"
    coll = db.get_collection(ARCHIVE_COLLECTION)

    if coll.count() == 0:
        return "(history index empty)"

    # over-fetch, then filter: drop self-echoes (the query itself, just
    # indexed), dedupe, and rank entries holding REAL tool output first —
    # the archive also contains past hallucinated answers, and grounded
    # excerpts are the antidote, not more model prose.

    r = coll.query(query_texts=[query],
                   n_results=min(4 * n, coll.count()),
                   include=["documents", "metadatas", "distances"])
    seen, hits = set(), []

    for doc, meta, dist in zip(r["documents"][0], r["metadatas"][0],
                               r["distances"][0]):
        if dist < 0.05:                       # the query echoing itself
            continue

        key = doc[:120]

        if key in seen:
            continue

        seen.add(key)
        hits.append((0 if "[tool]" in doc or "$ " in doc else 1, dist,
                     doc, meta))

    hits.sort(key=lambda h: (h[0], h[1]))
    out = []

    for _, _, doc, meta in hits[:n]:
        out.append(f"[{meta.get('ts','?')} · {meta.get('role','?')}"
                   f" · {meta.get('project', meta.get('checkout','?'))}]\n{doc[:400]}")

    return "\n\n".join(out) if out else "(no match)"


def main():
    request = json.load(sys.stdin)
    path = request["db_path"]
    os.makedirs(path, exist_ok=True)
    # A fresh native client per operation avoids stale process-local state.
    # Only history operations take this lock; corpus retrieval is unchanged.
    with open(os.path.join(path, ".history-index.lock"), "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        import chromadb
        db = chromadb.PersistentClient(path=path)
        action = request["action"]
        if action == "index":
            archive_index(db, request["record"], request["project"])
            result = ""
        elif action == "search":
            result = archive_search(db, request["query"], request["n"])
        elif action == "forget":
            result = archive_forget(db, request["pattern"])
        else:
            raise ValueError("unknown history-index operation")
        print(json.dumps({"result": result}, ensure_ascii=False))


if __name__ == "__main__":
    main()
