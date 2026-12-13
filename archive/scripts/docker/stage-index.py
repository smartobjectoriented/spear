#!/usr/bin/env python3
"""Export selected Chroma collections without copying or opening the host store.

The local persistent format is versioned by Chroma's SQLite migrations. Copy
only the selected rows and vector segment directories; rebuild their FTS index.
No embeddings are recomputed. Unknown schema/layouts fail closed. The build
host must stop indexing while exporting (including any Chroma writer).
"""
from __future__ import annotations

import argparse
from contextlib import closing
import json
import pathlib
import shutil
import sqlite3
import sys

REPO = pathlib.Path(__file__).resolve().parents[2]
# Chroma 1.5.x local SQLite/HNSW layout, including older stores migrated to it.
TABLES = {
    "tenants", "databases", "collections", "collection_metadata",
    "segments", "segment_metadata", "embeddings", "embedding_metadata",
    "embedding_metadata_array", "embedding_fulltext_search",
    "embeddings_queue", "embeddings_queue_config", "max_seq_id",
    "migrations", "maintenance_log", "acquire_write",
}
REQUIRED = TABLES - {"embedding_metadata_array", "maintenance_log", "acquire_write"}
MIGRATIONS = {"sysdb": 10, "metadb": 6, "embeddings_queue": 2}


def stamp(path):
    st = path.stat()
    return st.st_ino, st.st_size, st.st_mtime_ns, st.st_ctime_ns


def snapshot_stamp(index, dirs=()):
    db = index / "chroma.sqlite3"
    for suffix in ("-wal", "-journal"):
        side = pathlib.Path(str(db) + suffix)
        if side.exists() and side.stat().st_size:
            raise RuntimeError(f"{side} is active; stop index writers and checkpoint first")
    result = {str(db): stamp(db)}
    for directory in dirs:
        if directory.is_symlink():
            raise RuntimeError(f"unexpected symlink: {directory}")
        if directory.exists():
            for path in sorted(directory.rglob("*")):
                if path.is_symlink() or not (path.is_file() or path.is_dir()):
                    raise RuntimeError(f"unexpected segment entry: {path}")
                result[str(path)] = stamp(path)
            result[str(directory)] = stamp(directory)
    return result


def export_index(index, out, keep):
    """keep maps Chroma collection names to human-readable corpus names."""
    db = index / "chroma.sqlite3"
    if out.exists():
        raise RuntimeError(f"staging destination already exists: {out}")
    before_db = snapshot_stamp(index)
    out.mkdir(parents=True)
    try:
        with closing(sqlite3.connect(out / "chroma.sqlite3", uri=True)) as con:
            con.execute("ATTACH DATABASE ? AS src", (db.resolve().as_uri() + "?mode=ro&immutable=1",))
            tables = {r[1] for r in con.execute("PRAGMA src.table_list")
                      if r[2] in ("table", "virtual") and not r[1].startswith("sqlite_")}
            versions = dict(con.execute("SELECT dir,max(version) FROM src.migrations GROUP BY dir"))
            if not REQUIRED <= tables <= TABLES or versions != MIGRATIONS:
                raise RuntimeError(f"unsupported Chroma schema: tables={sorted(tables)}, migrations={versions}")
            databases = con.execute("SELECT name,tenant_id FROM src.databases").fetchall()
            if databases != [("default_database", "default_tenant")]:
                raise RuntimeError("only the default local SPEAR database is supported")
            con.execute("CREATE TEMP TABLE wanted(id TEXT PRIMARY KEY)")
            for name in keep:
                con.execute("INSERT INTO wanted SELECT id FROM src.collections WHERE name=?", (name,))
            segments = con.execute(
                "SELECT id,type,scope FROM src.segments WHERE collection IN (SELECT id FROM wanted)"
            ).fetchall()
            dirs = []
            for sid, kind, scope in segments:
                # UUIDs are directory names, never paths supplied by metadata.
                import uuid
                if str(uuid.UUID(sid)) != sid:
                    raise RuntimeError(f"invalid segment id: {sid}")
                if (kind, scope) == ("urn:chroma:segment/vector/hnsw-local-persisted", "VECTOR"):
                    dirs.append(index / sid)
                elif (kind, scope) != ("urn:chroma:segment/metadata/sqlite", "METADATA"):
                    raise RuntimeError(f"unsupported segment type: {kind}/{scope}")
            before = snapshot_stamp(index, dirs)
            if before_db[str(db)] != before[str(db)]:
                raise RuntimeError("source index changed during export")

            # Recreate the real tables, not the FTS shadow tables. Rebuild
            # secondary indexes after inserting the selected rows.
            schema = con.execute(
                "SELECT name,sql FROM src.sqlite_master WHERE type='table' AND sql IS NOT NULL"
            ).fetchall()
            for name, sql in schema:
                if name in tables:
                    con.execute(sql)

            def copy(table, where=""):
                if table in tables:
                    con.execute(f'INSERT INTO main."{table}" SELECT * FROM src."{table}" {where}')

            for table in ("tenants", "databases", "migrations", "embeddings_queue_config"):
                copy(table)
            copy("collections", "WHERE id IN (SELECT id FROM wanted)")
            copy("collection_metadata", "WHERE collection_id IN (SELECT id FROM wanted)")
            copy("segments", "WHERE collection IN (SELECT id FROM wanted)")
            copy("segment_metadata", "WHERE segment_id IN (SELECT id FROM main.segments)")
            copy("max_seq_id", "WHERE segment_id IN (SELECT id FROM main.segments)")
            print("   index    exporting selected documents and metadata", flush=True)
            copy("embeddings", "WHERE segment_id IN (SELECT id FROM main.segments)")
            for table in ("embedding_metadata", "embedding_metadata_array"):
                if table in tables:
                    con.execute(f"INSERT INTO main.{table} SELECT m.* FROM main.embeddings e "
                                f"CROSS JOIN src.{table} m ON m.id=e.id")
            print("   index    rebuilding selected full-text search index", flush=True)
            con.execute("INSERT INTO main.embedding_fulltext_search(rowid,string_value) "
                        "SELECT f.id,f.c0 FROM main.embeddings e "
                        "CROSS JOIN src.embedding_fulltext_search_content f ON f.id=e.id")
            copy("embeddings_queue",
                 "WHERE topic IN (SELECT 'persistent://default/default/' || id FROM wanted)")
            # Global maintenance/lock history is not collection content.
            print("   index    building SQLite metadata indexes", flush=True)
            for sql, in con.execute("SELECT sql FROM src.sqlite_master WHERE type IN ('index','trigger') "
                                    "AND sql IS NOT NULL"):
                con.execute(sql)
            con.commit()
            counts = dict(con.execute(
                "SELECT c.name,count(e.id) FROM main.collections c "
                "LEFT JOIN main.segments s ON s.collection=c.id AND s.scope='METADATA' "
                "LEFT JOIN main.embeddings e ON e.segment_id=s.id GROUP BY c.name"))
            print("   index    checking staged SQLite integrity", flush=True)
            if con.execute("PRAGMA main.quick_check").fetchone() != ("ok",):
                raise RuntimeError("staged SQLite integrity check failed")
        print("   index    copying selected vector segments", flush=True)
        for directory in dirs:
            if directory.is_dir():
                shutil.copytree(directory, out / directory.name)
        if snapshot_stamp(index, dirs) != before:
            raise RuntimeError("source index changed during export; stop writers and retry")
        return counts
    except BaseException:
        shutil.rmtree(out)
        raise


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--bake", default="", help="comma-separated corpus names")
    ap.add_argument("--registry", default=str(REPO / "docker/projects.docker.json"))
    ap.add_argument("--index", default=str(REPO / "client/chromadb"))
    ap.add_argument("out")
    args = ap.parse_args()
    index, out = pathlib.Path(args.index), pathlib.Path(args.out)
    if not (index / "chroma.sqlite3").is_file():
        out.mkdir(parents=True, exist_ok=True)
        print(f"   index    (none at {index} — image carries no index)", flush=True)
        return 0
    registry = json.loads(pathlib.Path(args.registry).read_text())
    keep = {}
    for name in filter(None, args.bake.split(",")):
        spec = registry.get(name, {})
        if spec.get("collection"):
            keep[spec["collection"]] = name
        else:
            print(f"   index    {name} not in image registry", file=sys.stderr)
    print(f"   index    exporting {len(keep)} selected collections (no full copy/VACUUM)", flush=True)
    counts = export_index(index, out, keep)
    for collection, name in sorted(keep.items(), key=lambda kv: kv[1]):
        if collection in counts:
            print(f"   index    {name:<16} {collection}  ({counts[collection]} chunks)", flush=True)
        else:
            print(f"   index    {name:<16} NO INDEX on this host", file=sys.stderr)
    size = sum(p.stat().st_size for p in out.rglob("*") if p.is_file())
    print(f"   index    {len(counts)} collections kept: {size / 2**20:.0f} MB", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
