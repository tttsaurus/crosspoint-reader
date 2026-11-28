from dataclasses import dataclass
import os
from pathlib import Path


@dataclass(frozen=True)
class Settings:
    data_dir: Path
    bind_host: str = "127.0.0.1"
    port: int = 8765
    provider: str = "fixture"
    provider_url: str | None = None
    provider_token: str | None = None
    max_artifact_bytes: int = 512 * 1024
    max_cache_bytes: int = 1024 * 1024 * 1024

    def __post_init__(self):
        if self.provider not in ("fixture", "disabled", "fanqie-api"):
            raise ValueError("unknown SERIAL_PROVIDER")
        if not 1 <= self.port <= 65535 or self.max_cache_bytes <= 0 or not 1 <= self.max_artifact_bytes <= 512 * 1024:
            raise ValueError("invalid port or cache/artifact limit")

    @classmethod
    def from_env(cls) -> "Settings":
        return cls(
            data_dir=Path(os.environ.get("SERIAL_DATA_DIR", "./serial-data")).expanduser(),
            bind_host=os.environ.get("SERIAL_BIND_HOST", "127.0.0.1"),
            port=int(os.environ.get("SERIAL_PORT", "8765")),
            provider=os.environ.get("SERIAL_PROVIDER", "fixture"),
            provider_url=os.environ.get("FANQIE_API_URL"),
            provider_token=os.environ.get("FANQIE_API_TOKEN"),
            max_artifact_bytes=int(os.environ.get("SERIAL_MAX_ARTIFACT_BYTES", str(512 * 1024))),
            max_cache_bytes=int(os.environ.get("SERIAL_MAX_CACHE_BYTES", str(1024 * 1024 * 1024))),
        )
