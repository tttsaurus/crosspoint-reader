"""Shared provider concurrency, conservative rate limiting and circuit breaker."""
import threading
import time
from .base import ProviderError


class ProviderGate:
    def __init__(self, provider, requests_per_second: float = 1.0):
        self.provider = provider
        self.minimum_interval = 1.0 / requests_per_second
        self.slots = threading.BoundedSemaphore(2)
        self.lock = threading.Lock()
        self.last_start = 0.0
        self.transient_failures = 0
        self.open_until = 0.0
        self.probe_active = False

    def call(self, method: str, *args):
        now = time.monotonic()
        with self.lock:
            if now < self.open_until:
                raise ProviderError("PROVIDER_UNAVAILABLE", "Provider circuit is temporarily open", True)
            half_open = self.open_until > 0
            if half_open and self.probe_active:
                raise ProviderError("PROVIDER_UNAVAILABLE", "Provider health probe is already running", True)
            if half_open: self.probe_active = True
        try:
            with self.slots:
                with self.lock:
                    delay = self.minimum_interval - (time.monotonic() - self.last_start)
                    self.last_start = max(time.monotonic(), self.last_start + self.minimum_interval)
                if delay > 0: time.sleep(delay)
                result = getattr(self.provider, method)(*args)
            with self.lock:
                self.transient_failures = 0
                self.open_until = 0.0
                self.probe_active = False
            return result
        except Exception as exc:
            with self.lock:
                if getattr(exc, "retryable", False):
                    self.transient_failures += 1
                    if self.transient_failures >= 3:
                        self.open_until = time.monotonic() + 60.0
                self.probe_active = False
            raise

    def capabilities(self): return self.provider.capabilities()
    @property
    def name(self): return self.provider.name
