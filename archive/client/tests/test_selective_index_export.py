"""Focused checks for the selective image index export."""
import hashlib
import importlib.util
import pathlib
import sqlite3
import subprocess
import sys
import tempfile
import unittest

REPO = pathlib.Path(__file__).resolve().parents[2]
spec = importlib.util.spec_from_file_location("stage_index", REPO / "scripts/docker/stage-index.py")
stage = importlib.util.module_from_spec(spec)
spec.loader.exec_module(stage)


def hashes(root):
    return {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in root.rglob("*") if p.is_file()}


class SelectiveIndexTests(unittest.TestCase):
    def test_export_keeps_vectors_metadata_and_fts_without_touching_source(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp)
            source, dest = root / "source", root / "dest"
            subprocess.run([sys.executable, "-c", """
import chromadb,sys
db=chromadb.PersistentClient(path=sys.argv[1])
for name in ('commons','project','unrelated'):
    col=db.create_collection(name, metadata={'scope':name})
    n=1100 if name=='project' else 3
    col.add(ids=[str(i) for i in range(n)],
            documents=[f'{name} marker {i}' for i in range(n)],
            metadatas=[{'path':f'{name}/{i}', 'rank':i} for i in range(n)],
            embeddings=[[float(i),1.0,2.0] for i in range(n)])
""", str(source)], check=True)
            before = hashes(source)
            self.assertEqual(stage.export_index(source, dest, {"project": "OpenCN"}), {"project": 1100})
            self.assertEqual(hashes(source), before)
            with sqlite3.connect(dest / "chroma.sqlite3") as con:
                self.assertEqual(con.execute("SELECT name FROM collections").fetchall(), [("project",)])
                segments = {r[0] for r in con.execute("SELECT id FROM segments")}
                self.assertTrue(all(p.name in segments for p in dest.iterdir() if p.is_dir()))
                self.assertFalse(con.execute("SELECT 1 FROM embedding_metadata WHERE string_value LIKE 'unrelated%'").fetchone())
            subprocess.run([sys.executable, "-c", """
import chromadb,sys,numpy as np
a=chromadb.PersistentClient(path=sys.argv[1]).get_collection('project')
b=chromadb.PersistentClient(path=sys.argv[2]).get_collection('project')
assert b.count()==a.count()==1100
assert b.metadata==a.metadata
for col in (a,b):
    r=col.get(ids=['0','1099'],include=['documents','metadatas','embeddings'])
    assert r['documents']==['project marker 0','project marker 1099']
    assert r['metadatas'][1]['rank']==1099
    assert np.allclose(r['embeddings'],[[0,1,2],[1099,1,2]])
    assert col.get(where_document={'$contains':'marker 1099'})['ids']==['1099']
q=dict(query_embeddings=[[1099.0,1.0,2.0]],n_results=3)
assert a.query(**q)['ids']==b.query(**q)['ids']
""", str(source), str(dest)], check=True)

    def test_active_wal_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = pathlib.Path(tmp) / "source"
            source.mkdir()
            (source / "chroma.sqlite3").touch()
            (source / "chroma.sqlite3-wal").write_bytes(b"active")
            with self.assertRaisesRegex(RuntimeError, "stop index writers"):
                stage.export_index(source, pathlib.Path(tmp) / "dest", {})


if __name__ == "__main__":
    unittest.main()
