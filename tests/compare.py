import json
import sqlite3
import sys
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from compare import run


class Audit(unittest.TestCase):
    def setUp(self):
        state = tempfile.TemporaryDirectory()
        self.addCleanup(state.cleanup)
        root = Path(state.name)
        self.args = Namespace(state=root, user="listener", begin=10, until=200,
                              history=root/"external.json")
        self.db = sqlite3.connect(root/"audit.sqlite3")
        self.addCleanup(self.db.close)
        self.db.execute("""CREATE TABLE events(id INTEGER PRIMARY KEY, at_ms,user,kind,
                         play_id,queue_id,attempt,started,artist,title,album,duration,played,code)""")
        queue = sqlite3.connect(root/"queue.sqlite3")
        queue.execute("CREATE TABLE pending(id,user)")
        queue.close()
        self.db.execute("INSERT INTO events (at_ms,user,kind) VALUES (10000,'listener','open')")
        for kind, at, row, attempt in [
                ("start",11,0,0),("formatted",11,0,0),("queued",55,9,0),
                ("attempt",56,9,8),("reply",57,9,8),("finish",90,0,0),("change",90,0,0)]:
            self.db.execute("""INSERT INTO events(at_ms,user,kind,play_id,queue_id,attempt,started,
                artist,title,album,duration,played,code) VALUES (?,'listener',?,?,?,?,11,
                'Singer','Song','Release',80,79,0)""",(at*1000,kind,2,row,attempt))
        self.db.commit()
        self.remote = {"artist":{"#text":"Singer"},"name":"Song","album":{"#text":"Release"},
                       "date":{"uts":"11"}}
        self.write([self.remote])

    def write(self, tracks, user="listener", until=200, total=None):
        data = {"user":user,"to":until,"scrobbles":tracks,
                "total":len(tracks) if total is None else total}
        self.args.history.write_text(json.dumps(data))

    def test_real_export_required(self):
        self.args.history = None
        report, status = run(self.args)
        self.assertEqual((report["verdict"], status),("LOCAL_ONLY",2))

    def test_restored_pause(self):
        self.db.execute("DELETE FROM events WHERE id>3")
        self.db.execute("INSERT INTO events SELECT 4,11010,user,'pause',2,0,0,0,artist,title,album,duration,0,0 FROM events WHERE id=2")
        self.db.execute("INSERT INTO events SELECT 5,11020,user,'start_paused',0,0,0,11,artist,title,album,duration,0,0 FROM events WHERE id=2")
        self.db.commit()
        self.args.history = None
        report, status = run(self.args)
        self.assertEqual(report["local"], {"restore_notification":1, "restored_paused":1})
        self.assertEqual(status,2)

    def test_control(self):
        self.assertEqual(run(self.args)[1],0)

    def test_accepted_but_missing(self):
        self.write([{"@attr":{"nowplaying":"true"}}],total=0)
        report,status = run(self.args)
        self.assertEqual(status,1)
        self.assertEqual(report["matches"]["absent"],1)

    def test_duplicate(self):
        self.write([self.remote,self.remote])
        report,status = run(self.args)
        self.assertEqual(status,1)
        self.assertEqual(report["extra"][0]["reason"],"possible_duplicate")

    def test_not_enqueued(self):
        self.db.execute("DELETE FROM events WHERE queue_id=9")
        self.db.commit()
        report,status = run(self.args)
        self.assertEqual(status,1)
        self.assertIn("never_queued",report["plays"][0]["issues"])

    def test_early_submission(self):
        self.db.execute("UPDATE events SET played=3 WHERE kind IN ('finish','change')")
        self.db.commit()
        report,status = run(self.args)
        self.assertEqual(status,1)
        self.assertIn("queued_without_confirmed_play",report["plays"][0]["issues"])

    def test_repeated_track(self):
        self.db.execute("INSERT INTO events SELECT id+10,at_ms+90000,user,kind,play_id+10,"
                        "queue_id+10,attempt+10,started+90,artist,title,album,duration,played,code "
                        "FROM events WHERE id>1")
        self.db.commit()
        report,status = run(self.args)
        self.assertEqual(status,1)
        self.assertEqual(report["matches"],{"matched":1,"absent":1})

    def test_reject_wrong_window_account_count(self):
        for options in ({"until":150},{"user":"other"},{"total":50}):
            self.write([self.remote],**options)
            with self.assertRaises(ValueError):
                run(self.args)


if __name__ == "__main__":
    unittest.main()
