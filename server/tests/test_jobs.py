import threading
import pytest
from serial_server.jobs import JobRunner
from serial_server.store import Store
from serial_server.providers.base import ProviderError
from serial_server.providers.gate import ProviderGate


def test_deduplicates_only_identical_inflight_operations(tmp_path):
    runner = JobRunner(Store(tmp_path, 1024 * 1024))
    release = threading.Event()
    def waiting(publish):
        release.wait(3)
        return []
    try:
        job, created = runner.submit('prepare', 'book', waiting, 'chapter-a')
        assert created
        assert runner.submit('prepare', 'book', waiting, 'chapter-a') == (job, False)
        with pytest.raises(RuntimeError): runner.submit('prepare', 'book', waiting, 'chapter-b')
        with pytest.raises(RuntimeError): runner.submit('refresh', 'book', waiting)
    finally:
        release.set()
        runner.pool.shutdown(wait=True)


def test_restart_marks_inflight_retryable(tmp_path):
    db = Store(tmp_path, 1024 * 1024)
    with db.connect() as connection:
        connection.execute("INSERT INTO jobs VALUES('id','prepare','b','running','[]',NULL,datetime('now'),datetime('now'))")
    runner = JobRunner(db)
    try:
        assert runner.get('id')['state'] == 'retryable'
    finally: runner.pool.shutdown(wait=True)


def test_provider_breaker_does_not_hit_upstream_after_three_failures():
    class Failed:
        calls = 0
        def get_book(self, _):
            self.calls += 1
            raise ProviderError('PROVIDER_UNAVAILABLE', 'offline', True)
    provider = Failed()
    gate = ProviderGate(provider)
    gate.minimum_interval = 0
    for _ in range(4):
        with pytest.raises(ProviderError): gate.call('get_book', 'book')
    assert provider.calls == 3
