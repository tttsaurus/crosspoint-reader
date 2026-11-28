# Serial reader device storage

The optional store is rooted at `/.crosspoint/serial`. All references are gated by `CROSSPOINT_SERIAL_READER`. Book directory keys are lowercase SHA-256 of opaque IDs; artifact paths use only the artifact digest. IDs use `[A-Za-z0-9._:-]` and never become raw paths.

## Protected state

Small state uses two alternating files containing a little-endian magic/schema/generation/length/CRC-32 header and payload. The writer explicitly closes and rereads a candidate before replacing one generation. Recovery selects the highest valid committed generation. It discards abandoned `.0.tmp`/`.1.tmp` records rather than promoting them as user state.

Config/progress payloads cap at 4 KiB; shelf and per-book metadata at 32 KiB. Both generations and temporary candidates count against the 1 MiB protected-state budget. At most 100 book-record folders are supported, including removed shelf entries whose progress is retained. These are upper bounds: bytes can run out before row counts. A full/corrupt protected store refuses writes instead of deleting reading progress. Save progress no more often than every 15 seconds during ordinary reading, and force it when leaving/sleeping/changing chapters. Sequence numbers strictly increase; a Unicode-scalar body offset survives layout changes. Page hints are secondary.

The protected-state cap is separate from cache eviction. Configuration, progress, bookmarks and clippings are never eviction candidates. Removing a shelf entry records one durable deletion operation; it does not discard its protected history. Back up before manual history cleanup.

## Artifacts and layout

One staging object streams through SHA-256. Commit requires the exact expected length, digest and valid artifact-v1 EPUB before publication. An object is at most 512 KiB, representing at most 256 KiB of normalized text. The ZIP must contain exactly the packager's five `ZIP_STORED` members, no encryption, descriptors, symlinks, extra fields or comments, safe local/central agreement and correct member CRCs. XML is parsed with bounded depth/tokens and allowed tags/attributes; controlled namespace URIs and literal story URLs are permitted, while active tags, external resources, declarations and custom entities are rejected. OPF must have one spine and one item reference. Pinning revalidates SHA/ZIP/XML before the reader opens a persisted object; length alone is not sufficient integrity evidence.

The index has at most 256 `(book,digest)` ownership records. Defaults are 32 MiB globally and 8 MiB per book. Full object and measured derived-layout bytes are charged to every owner, so deduplication is conservative. One reader pin protects its current artifact; acquisition also protects that book's saved-progress revision. LRU eviction removes eligible ownership records and deletes shared files only after the last owner is gone. The current reader releases its pin only after section/EPUB/font handles are closed. Network acquisition and reader layout never run concurrently.

Before a chapter opens, the reader reserves 4 MiB within global/per-book quotas, evicting eligible data if needed. Each section `.bin`/`.part` has a hard 1 MiB write limit, enforced by the firmware HAL under its storage mutex. Rejected writes abort the build before publication. Four MiB covers the old and candidate section files, the bounded extracted HTML and small package metadata. A chapter that does not fit fails without resetting its protected anchor. This limit adds no fields or calls to stock builds.

Startup prunes missing object references, remeasures derived layout, removes unreferenced objects/layouts and abandons incomplete staging. Walks are bounded to eight directory levels and 1024 entries per subtree; the index and book-directory counts are bounded too. Unknown/corrupt entries fail recovery. On reader teardown, layout accounting is updated before the next cache admission. No external program may mutate this tree while firmware owns storage; USB ownership waits for the worker to stop.

## Memory and SD admission

Candidate start watermarks are 128 KiB internal free / 48 KiB largest block and 2 MiB PSRAM free / 512 KiB largest block. An admitted operation can continue to 96 KiB / 32 KiB internal and 1 MiB / 256 KiB PSRAM. These numbers require X4 Classic device qualification. They are separate heaps, not a combined free-byte reading.

The store retains a checked roughly 20 KiB PSRAM index and 4 KiB PSRAM state workspace. Its reusable I/O buffer is 1 KiB. Each cold JSON document uses a bounded 128 KiB PSRAM arena; nested response/metadata operations can coexist. The finite worker has an 8 KiB internal stack, a 32 KiB PSRAM JSON-response buffer, and transport-owned 3,585-byte PSRAM HTTP workspace. Large buffers do not fall back to internal RAM. XML validation uses the existing Expat engine, limits depth to 32, unfinished tags to 1024 bytes and entity-reference tokens to 32 bytes, and checks parser allocation failure. MicroLink's task stacks, TLS, queues, peer maps and buffers remain additional measured costs; its PSRAM allocation helpers are patched to refuse fallback.

SD admission preserves the larger of 64 MiB or five percent of mounted capacity. Because the SDK caches used-space statistics, admission additionally reserves the entire module cache/state budget when checking free space; opening a chapter also reserves its layout headroom. The conservative check can refuse work earlier than the nominal reserve. Existing bounded caches and the normal font owner are reused; no second framebuffer, glyph engine or speculative renderer is introduced.
