# Serial reader host service

This single-owner FastAPI service caches directory metadata in SQLite and immutable chapter EPUBs in a content-addressed directory. It defaults to the deterministic fixture provider and binds to loopback. It does not poll upstream or run a web administration UI.

## Install and run

Use Python 3.11 or newer in a dedicated virtual environment:

```sh
cd server
python -m venv .venv
. .venv/bin/activate
python -m pip install -r requirements.lock
python -m pip install -e . --no-deps
serial-server pair --label "X4 Classic"
serial-server serve
```

Pairing prints the bearer token once. Enter it into the reader's connection settings and retain it in the owner's password manager if recovery is needed. To revoke a token, run `serial-server revoke`; the token is read without terminal echo. Create a replacement token with `pair` after revocation. Tokens are stored as SHA-256 hashes in `serial.sqlite3`.

Settings are environment variables:

| Variable | Default | Meaning |
| --- | --- | --- |
| `SERIAL_DATA_DIR` | `./serial-data` | SQLite, artifact directory and instance ID |
| `SERIAL_BIND_HOST` | `127.0.0.1` | Listener address |
| `SERIAL_PORT` | `8765` | Listener port |
| `SERIAL_PROVIDER` | `fixture` | `fixture`, `disabled`, or `fanqie-api` |
| `FANQIE_API_URL` | unset | Base URL for an independently operated adapter |
| `FANQIE_API_TOKEN` | unset | Optional upstream bearer token |
| `SERIAL_MAX_CACHE_BYTES` | `1073741824` | Combined cached chapter-text and artifact quota |

Do not bind publicly. For a tailnet deployment, bind to the host's tailnet address and add a host firewall rule allowing only the intended tailnet interface and device. Give the device least-privilege tailnet access to this listener. The API itself authenticates every reader call with a paired token. Do not expose this service through a public reverse proxy.

## Provider configuration

`fixture` serves `fixture:demo` with 12 deterministic chapters. `disabled` supports cached shelf, metadata, artifacts and progress but rejects uncached imports. `fanqie-api` requires `FANQIE_API_URL`; the adapter uses fixed book and chapter paths, a 10-second request budget plus per-read timeout, redirects off, and response size checks. Its route/body mapping follows the pinned wrapper revision documented in serial-api.md and is covered by a mock transport test; live availability remains unverified. It performs no browser login, page scraping, arbitrary URL fetch, or credential forwarding to reader-supplied hosts.

The app does not schedule background refreshes. Refresh and chapter preparation happen only after an explicit authenticated request. Provider outages do not invalidate cached metadata or artifacts. A shared provider gate limits upstream work to two concurrent calls and one request per second. Three transient failures open a 60-second circuit; one half-open probe checks recovery. Provider work runs in a bounded two-thread executor; at most 16 jobs can be queued or running. Restarted in-flight jobs become retryable records, not automatic retries. Completed job history is capped at 256 records after each completion and pruned after 24 hours on startup.

## Storage, backup and recovery

Stop the service before backup. Copy `serial.sqlite3` together with the full `artifacts/` directory and `instance-id`; restore all three as one set. SQLite WAL files may exist while the server is running, which is why a stopped-service copy is the simple supported backup method. Orphaned temporary/object files are safe to remove only while stopped and after checking database references. The configured cache quota counts cached chapter text plus EPUB files and evicts older cache entries first. SQLite's physical file may retain free pages after eviction, so leave disk headroom for database growth and backups.

Readiness is available at `/v1/health/ready`; liveness is `/v1/health/live`. Logs should be managed by the service supervisor. Never log `Authorization` headers, provider tokens, or full upstream response bodies. Run one process only: the bounded job queue is process-local and multi-worker claiming is not implemented.

## Limits and verification

The reader API, exact caps, canonical progress anchor, current provider route assumptions and fixture examples are documented in [serial-api.md](serial-api.md). Tests are under `server/tests/`. The host tests can be run from `server/` with the locked dependencies above using `python -m pytest`. The firmware client uses this protocol. Mock-provider and host-store checks have passed; live Fanqie and device qualification remain pending. Follow [serial-validation.md](serial-validation.md) before release.
