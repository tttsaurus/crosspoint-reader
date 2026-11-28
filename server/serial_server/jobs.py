"""Small in-process executor with bounded admission and persisted outcomes."""
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone, timedelta
import json
import secrets
import threading


class JobRunner:
    def __init__(self, store, capacity: int = 16):
        self.store, self.capacity = store, capacity
        self.pool = ThreadPoolExecutor(max_workers=2, thread_name_prefix="serial-job")
        self.lock = threading.Lock()
        self.active_by_book: dict[str, tuple[str, tuple[str, str | None]]] = {}
        self._recover()

    def _recover(self):
        with self.store.connect() as db:
            db.execute("UPDATE jobs SET state='retryable',error=? WHERE state IN ('queued','running')", (json.dumps({"code":"INTERRUPTED","retryable":True,"message":"Host restarted during job"}),))
            cutoff = (datetime.now(timezone.utc) - timedelta(hours=24)).isoformat()
            db.execute("DELETE FROM jobs WHERE created_at<?", (cutoff,))
            db.execute("DELETE FROM jobs WHERE job_id IN (SELECT job_id FROM jobs ORDER BY created_at DESC LIMIT -1 OFFSET 256)")

    def submit(self, kind: str, book_id: str | None, function, identity: str | None = None):
        with self.lock:
            if book_id and book_id in self.active_by_book:
                active_id, active_identity = self.active_by_book[book_id]
                if active_identity != (kind, identity):
                    raise RuntimeError("a different operation is running for this book")
                return active_id, False
            with self.store.connect() as db:
                count = db.execute("SELECT COUNT(*) FROM jobs WHERE state IN ('queued','running')").fetchone()[0]
            if count >= self.capacity:
                raise OverflowError("job queue is full")
            job_id, now = secrets.token_hex(12), datetime.now(timezone.utc).isoformat()
            with self.store.connect() as db:
                db.execute("INSERT INTO jobs VALUES(?,?,?,'queued','[]',NULL,?,?)", (job_id,kind,book_id,now,now))
            if book_id: self.active_by_book[book_id] = (job_id, (kind, identity))
            self.pool.submit(self._run, job_id, book_id, function)
            return job_id, True

    def _run(self, job_id, book_id, function):
        now = datetime.now(timezone.utc).isoformat()
        with self.store.connect() as db: db.execute("UPDATE jobs SET state='running',updated_at=? WHERE job_id=?", (now,job_id))
        try:
            def publish(payload):
                now = datetime.now(timezone.utc).isoformat()
                with self.store.connect() as db:
                    db.execute("UPDATE jobs SET result=?,updated_at=? WHERE job_id=?", (json.dumps([x.model_dump(mode="json") if hasattr(x,"model_dump") else x for x in payload],separators=(",",":")),now,job_id))
            result = function(publish)
            state, error = "succeeded", None
            payload = [x.model_dump(mode="json") if hasattr(x,"model_dump") else x for x in result]
        except Exception as exc:
            state, payload = "failed", []
            error = json.dumps({"code":getattr(exc,"code","JOB_FAILED"),"retryable":getattr(exc,"retryable",False),"message":str(exc)[:256]})
        now = datetime.now(timezone.utc).isoformat()
        with self.store.connect() as db: db.execute("UPDATE jobs SET state=?,result=?,error=?,updated_at=? WHERE job_id=?", (state,json.dumps(payload,separators=(",",":")),error,now,job_id))
        with self.store.connect() as db:
            db.execute("DELETE FROM jobs WHERE state NOT IN ('queued','running') AND job_id IN (SELECT job_id FROM jobs WHERE state NOT IN ('queued','running') ORDER BY created_at DESC LIMIT -1 OFFSET 256)")
        with self.lock:
            if book_id and self.active_by_book.get(book_id, (None, None))[0] == job_id: del self.active_by_book[book_id]

    def get(self, job_id: str):
        with self.store.connect() as db: return db.execute("SELECT * FROM jobs WHERE job_id=?", (job_id,)).fetchone()
