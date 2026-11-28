# X4 Classic serial reader

This downstream build adds a Fanqie shelf to CrossPoint on Xteink X4 Classic. It uses the Classic's ESP32-S3 and 8 MiB PSRAM; ordinary X3/X4 ESP32-C3 builds do not include it. The existing EPUB, incremental layout and font engines render small immutable chapter EPUBs. Software checks do not establish device performance or battery life.

Build `pio run -e x4c-serial` using the repository's normal environment. Stock `x4c` and release targets remain separate. Do not install a firmware image for a different board. Back up the SD card and existing settings before device qualification.

For USB installation and repeated hardware tests, use the
[device test helper](serial-device-testing.md). It combines the normal build,
device checks, Flash backup, upload and bounded serial capture.

## First connection

1. Install the [host service](serial-server.md), create a paired device token, and keep `SERIAL_PROVIDER=fixture` for the first test. On the computer, join the intended tailnet and bind the service to that computer's numeric Tailscale IPv4 address. The default service port is 8765. Restrict tailnet grants and the host firewall to the reader and this service.
2. Open **Serial books** on the reader's home screen. It replaces the optional plugin/OPDS shortcut in this build; ordinary file reading and file transfer remain available. Open **Connection**, enter the host's `100.64.0.0/10` IPv4 address, port and device token. Partial settings are saved between fields. MagicDNS names and LAN/public addresses are unsupported.
3. Choose **Test connection**, select Wi-Fi, then open the displayed Tailscale login URL on a phone or computer. The device keeps its tailnet identity in MicroLink's NVS namespace. The API token is separate and stored in the protected SD configuration. **Forget tailnet** removes the device's local tailnet identity; revoke the old node in the tailnet console if required.
4. Import `demo` and open a cached chapter. After a successful operation, the status says that the connection is closed. Choose a CJK-capable SD reader font for Chinese chapters. The serial build also offers a partial Simplified Chinese translation; untranslated standard screens fall back to English. Chinese UI glyph coverage depends on the configured fonts.
5. For real books, separately deploy the optional [fanqie-api provider](serial-api.md), configure its URL on the host, restart the host service, and import a numeric book ID or an approved `fanqienovel.com/page/<id>` link. Live upstream availability is unverified. Search is explicitly unsupported.

## Reading and updates

Opening the shelf, reading a cached chapter, changing pages, returning from sleep and reading the next cached chapter do not start a serial network session. Cached chapter changes stay within the reader activity so the normal reader font caches remain available. The recent-books entry represents the logical book, rather than each hidden EPUB artifact. Short Back returns to that book's serial screen; long Back returns home.

An uncached chapter starts one acquisition after Wi-Fi selection. The requested chapter has priority; at most eight following chapters are optional prefetch. Prefetch may stop earlier because of quota, memory, cancellation or the time budget. The host can finish preparing after the device disconnects; retrying later can reuse that result. Directory pages contain at most 32 rows. A known end of the cached directory does not automatically check for new chapters: use **Check updates** explicitly.

**Sync shelf** replays offline shelf removals before downloading the host shelf. When invoked inside a book it also uploads that book's saved progress. Successful refresh and chapter preparation upload that book's progress too. Progress is first committed locally, ordered by sequence and bound to the book, chapter, content revision and Unicode-scalar text position. A failed upload does not prevent offline resume. There is no automatic remote-position pull or cross-device merge. A saved revision is kept when present; opening a different revision does not silently overwrite its saved anchor.

**Remove from shelf** removes the follow entry and queues one durable host removal. It retains local progress and existing chapter objects until cache eviction. It does not delete the host book metadata. Protected history has a fixed total budget, including removed books; the module refuses further writes when that budget is exhausted. Back up state before any manual cleanup.

The displayed percentage and page count are chapter-local. The directory uses the last successful host check, not a claim that offline metadata is current. An unavailable host/provider leaves committed chapters and progress readable. Authentication, provider availability, incompatible replies, low resources and cache exhaustion have separate status messages. Damaged cache data is refused before opening; keep the original progress and reacquire a valid artifact.

## Limits and recovery

The defaults are 32 MiB for chapter objects and derived layouts globally, 8 MiB per book, 256 ownership records, and 1 MiB of protected state. Each directory page and artifact-description list holds at most 32 entries; the shelf has at most 100 entries. A per-file or aggregate byte cap can be reached before a row cap. Protected book-record folders are also bounded to 100, including removed books. Cache eviction does not erase configuration, progress, bookmarks or clippings.

One artifact is at most 512 KiB, representing at most 256 KiB of normalized UTF-8 text. Layout writes have a 1 MiB limit per section file; a 4 MiB reservation covers its previous/temporary copies, extracted HTML and package metadata. A chapter that cannot be laid out within this limit fails safely. No extra framebuffer or new glyph cache is allocated. [Cache ownership and watermarks](serial-cache.md) describe the resource policy; the initial memory watermarks still require measurement on the actual device.

A normal join has a 30-second limit; interactive enrollment can use 120 seconds. After joining, the batch has a 90-second budget and a preparation job is polled for at most 15 seconds. The operation then stops MicroLink and switches Wi-Fi off. Activity changes, USB transfer and sleep wait for ownership to be released. If MicroLink cannot stop, its owner remains allocated and the main loop performs a controlled restart; live tasks are never freed to pretend shutdown succeeded.

State files use two CRC-checked generations. Startup discards abandoned staging/temp files, repairs missing-object references, remeasures layouts and removes unreferenced cache objects/layouts. Corrupt protected state or an index that cannot be validated is reported instead of resetting progress. Keep an SD backup for manual recovery. Secrets and content remain on the owner's SD card and host storage; pairing tokens should not be included in bug reports.

The [API contract](serial-api.md), [transport pin and patches](serial-network.md), [host operations](serial-server.md) and [device qualification procedure](serial-validation.md) are permanent documentation for this feature.

Directory refresh supports append-only chapter IDs. If a provider removes, inserts or reorders an existing chapter, the host returns `UPSTREAM_DIRECTORY_CHANGED` and retains the previous snapshot. A deliberate migration of that book requires an owner backup and explicit state cleanup; the reader does not guess a new position. Chapter title edits can be refreshed, while cached chapter text remains an immutable revision.
