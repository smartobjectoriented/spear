"""A crashing native history index must not crash the chat or lose its trace."""
import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch, MagicMock
from cli import corpus_search, session_history, archive_worker


class ArchiveIsolationTests(unittest.TestCase):
    def test_native_child_crash_is_not_empty_or_success(self):
        with patch.object(corpus_search.subprocess, "run",
                          return_value=subprocess.CompletedProcess([], -11, "", "")):
            self.assertIn("unavailable", corpus_search.archive_search("query"))
            self.assertIn("no deletion confirmed", corpus_search.archive_forget("query"))
            with patch.object(corpus_search, "_archive_warning", False):
                corpus_search.archive_index({"content": "x" * 100})
                self.assertTrue(corpus_search._archive_warning)

    def test_raw_archive_survives_native_child_crash(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(
                session_history, "ARCHIVE_FILE", str(Path(tmp, "history.jsonl"))), patch.object(
                corpus_search.subprocess, "run",
                return_value=subprocess.CompletedProcess([], -11, "", "")):
            session_history.archive_entry({"role": "user", "content": "x" * 100})
            rec = json.loads(Path(tmp, "history.jsonl").read_text())
            self.assertEqual(rec["content"], "x" * 100)

    def test_worker_result_and_payload(self):
        with patch.object(corpus_search.subprocess, "run",
                          return_value=subprocess.CompletedProcess(
                              [], 0, '{"result":"grounded excerpt"}', "")) as run:
            self.assertEqual(corpus_search.archive_search("query", 4), "grounded excerpt")
            args, kw = run.call_args
            self.assertTrue(args[0][-1].endswith("archive_worker.py"))
            self.assertEqual(json.loads(kw["input"])["n"], 4)
            self.assertNotIn("query", args[0])
            self.assertEqual(kw["timeout"], 45)

    def test_worker_index_preserves_collection_and_metadata(self):
        db = MagicMock()
        archive_worker.archive_index(db, {"content": "x" * 1600,
                                         "role": "user", "ts": "now"}, "project")
        db.get_or_create_collection.assert_called_once_with(
            name="edgem_archive", metadata={"hnsw:space": "cosine"})
        kw = db.get_or_create_collection.return_value.upsert.call_args.kwargs
        self.assertEqual(kw["documents"], ["x" * 1500])
        self.assertEqual(kw["metadatas"][0]["project"], "project")
