from contextlib import asynccontextmanager
from datetime import datetime, timezone
from hashlib import sha256
import base64
import json
import re
import secrets
from pathlib import Path
from urllib.parse import urlparse

from fastapi import Depends, FastAPI, Header, HTTPException, Request, Response
from fastapi.exceptions import RequestValidationError
from fastapi.responses import FileResponse, JSONResponse

from .config import Settings
from .jobs import JobRunner
from .packager import package_chapter, normalize_text, TEXT_LIMIT
from .providers import DisabledProvider, FanqieApiProvider, FixtureProvider, ProviderError, ProviderGate
from .schemas import ArtifactDescriptor, Book, ImportRequest, PrepareRequest, Progress, validate_utf8_bytes
from .store import Store

MAX_REQUEST = 8 * 1024
MAX_RESPONSE = 32 * 1024
JOB_HISTORY = 256


def create_app(settings: Settings | None = None, provider=None) -> FastAPI:
    settings = settings or Settings.from_env()

    @asynccontextmanager
    async def lifespan(app: FastAPI):
        settings.data_dir.mkdir(parents=True, exist_ok=True)
        app.state.store = Store(settings.data_dir, settings.max_cache_bytes)
        app.state.provider = provider or _make_provider(settings)
        app.state.provider_gate = ProviderGate(app.state.provider)
        app.state.jobs = JobRunner(app.state.store)
        yield
        app.state.jobs.pool.shutdown(wait=False, cancel_futures=True)

    app = FastAPI(title="CrossPoint Serial Reader API", version="1", lifespan=lifespan)

    @app.middleware("http")
    async def limit_wire_sizes(request: Request, call_next):
        if request.method in ("POST", "PUT", "PATCH"):
            body = bytearray()
            async for chunk in request.stream():
                body.extend(chunk)
                if len(body) > MAX_REQUEST:
                    return JSONResponse(status_code=413, content={"error":_error("LIMIT_EXCEEDED", "Request body exceeds 8 KiB", request_id="body-limit")})
            request._body = bytes(body)
            replayed = False
            async def replay_receive():
                nonlocal replayed
                if replayed:
                    return {"type":"http.request","body":b"","more_body":False}
                replayed = True
                return {"type":"http.request","body":bytes(body),"more_body":False}
            request._receive = replay_receive
        response = await call_next(request)
        if "application/json" in response.headers.get("content-type", ""):
            chunks = []
            size = 0
            async for chunk in response.body_iterator:
                size += len(chunk)
                if size > MAX_RESPONSE:
                    return JSONResponse(status_code=500, content={"error":_error("RESPONSE_LIMIT_EXCEEDED", "JSON response exceeded 32 KiB", request_id="response-limit")})
                chunks.append(chunk)
            return Response(content=b"".join(chunks), status_code=response.status_code, headers=dict(response.headers), media_type="application/json")
        return response

    async def auth(request: Request, authorization: str | None = Header(default=None)):
        if not authorization or not authorization.startswith("Bearer "):
            raise HTTPException(401, detail=_error("DEVICE_UNAUTHORIZED", "Pair this device with the host", request_id="auth"))
        if not request.app.state.store.valid_token(authorization[7:]):
            raise HTTPException(401, detail=_error("DEVICE_UNAUTHORIZED", "Device token is invalid or revoked", request_id="auth"))
        return True

    def store(request: Request): return request.app.state.store
    def active_provider(request: Request): return request.app.state.provider
    def provider_gate(request: Request): return request.app.state.provider_gate
    def runner(request: Request): return request.app.state.jobs

    @app.exception_handler(HTTPException)
    async def http_error_handler(request, exc):
        body = exc.detail if isinstance(exc.detail, dict) else _error(_http_code(exc.status_code), str(exc.detail), request_id="request")
        return JSONResponse(status_code=exc.status_code, content={"error": body})

    @app.exception_handler(RequestValidationError)
    async def validation_error_handler(request, exc):
        return JSONResponse(status_code=422, content={"error":_error("INVALID_REQUEST","Request fields are invalid or exceed their bounds",request_id="validation")})

    @app.get("/v1/health/live")
    def health_live(): return {"status": "live"}

    @app.get("/v1/health/ready")
    def health_ready(db: Store = Depends(store)):
        try:
            with db.connect() as conn: conn.execute("SELECT 1")
            return {"status": "ready", "database": True, "artifacts": db.artifacts.is_dir()}
        except Exception:
            raise HTTPException(503, detail=_error("STORAGE_UNAVAILABLE", "Storage is unavailable", request_id="ready"))

    @app.get("/v1/capabilities", dependencies=[Depends(auth)])
    def capabilities(p=Depends(active_provider)):
        return {"schema": 1, "api_major": 1, "artifact_version": 1, "features": {"search": False, "imports": True, "progress": True}, "limits": {"json_bytes": MAX_RESPONSE, "request_bytes": MAX_REQUEST, "array_page": 32, "chapter_text_bytes": TEXT_LIMIT, "artifact_bytes": min(settings.max_artifact_bytes, 512 * 1024)}, "server_instance_id": _instance_id(settings.data_dir), "provider": {"name": p.name, **p.capabilities()}}

    @app.get("/v1/shelf", dependencies=[Depends(auth)])
    def shelf(cursor: str | None = None, limit: int = 32, db: Store = Depends(store)):
        limit = max(1, min(limit, 32)); revision = db.shelf_revision(); offset = _cursor_decode(cursor, "shelf", revision)
        rows = db.shelf_page(offset, limit + 1)
        more = len(rows) > limit; rows = rows[:limit]
        items = [{"book_id": r["book_id"], "title": r["title"], "author": r["author"], "checked_at": r["checked_at"],
                  "chapter_count": db.chapter_count(r["book_id"])} for r in rows]
        return {"schema": 1, "revision": revision, "items": items, "next_cursor": _cursor_encode(offset + limit, "shelf", revision) if more else None}

    @app.put("/v1/shelf/items/{book_id}", dependencies=[Depends(auth)])
    def add_shelf(book_id: str, operation_id: str | None = Header(default=None, alias="X-Operation-ID"), db: Store = Depends(store)):
        if not db.book_metadata(book_id): raise HTTPException(404, detail=_error("NOT_FOUND", "Book is not cached", request_id="shelf"))
        if not operation_id or not re.fullmatch(r"[A-Za-z0-9._:-]{1,64}",operation_id): raise HTTPException(400, detail=_error("INVALID_OPERATION_ID","X-Operation-ID is required",request_id="shelf"))
        try: applied=db.apply_shelf_operation(operation_id,book_id,True)
        except ValueError: raise HTTPException(409,detail=_error("OPERATION_CONFLICT","Operation ID was reused",request_id="shelf"))
        return {"schema": 1, "book_id": book_id, "applied": applied}

    @app.delete("/v1/shelf/items/{book_id}", dependencies=[Depends(auth)])
    def remove_shelf(book_id: str, operation_id: str | None = Header(default=None, alias="X-Operation-ID"), db: Store = Depends(store)):
        if not operation_id or not re.fullmatch(r"[A-Za-z0-9._:-]{1,64}",operation_id): raise HTTPException(400, detail=_error("INVALID_OPERATION_ID","X-Operation-ID is required",request_id="shelf"))
        try: applied=db.apply_shelf_operation(operation_id,book_id,False)
        except ValueError: raise HTTPException(409,detail=_error("OPERATION_CONFLICT","Operation ID was reused",request_id="shelf"))
        return {"schema": 1, "book_id": book_id, "applied": applied}

    @app.get("/v1/search", dependencies=[Depends(auth)])
    def search(): raise HTTPException(501, detail=_error("CAPABILITY_UNSUPPORTED", "Provider search is unavailable", request_id="search"))

    @app.post("/v1/imports", dependencies=[Depends(auth)])
    def import_book(payload: ImportRequest, db: Store = Depends(store), p=Depends(active_provider), gate=Depends(provider_gate)):
        ref = _approved_provider_ref(payload.provider_ref)
        try:
            book = gate.call("get_book",ref)
            _validate_directory_extension(db, book)
            revision = _directory_revision(book)
            db.upsert_book(book, revision); db.add_shelf(book.book_id)
            return {"schema": 1, "book_id": book.book_id, "directory_revision": revision, "chapter_count": len(book.chapters)}
        except KeyError: raise HTTPException(404, detail=_error("NOT_FOUND", "Book was not found", request_id="import"))
        except ProviderError as exc:
            status = 503 if exc.retryable or exc.code == "PROVIDER_UNCONFIGURED" else 404 if exc.code == "NOT_FOUND" else 403 if exc.code == "CONTENT_UNAVAILABLE" else 502
            raise HTTPException(status, detail=_error(exc.code, exc.message, request_id="import", retryable=exc.retryable))

    @app.get("/v1/books/{book_id}", dependencies=[Depends(auth)])
    def get_book(book_id: str, db: Store = Depends(store)):
        row = db.book_metadata(book_id)
        if not row: raise HTTPException(404, detail=_error("NOT_FOUND", "Book is not cached", request_id="book"))
        return {"schema": 1, "book_id": row["book_id"], "title": row["title"], "author": row["author"], "description": row["description"], "directory_revision": row["directory_revision"], "checked_at": row["checked_at"], "chapter_count": db.chapter_count(book_id)}

    @app.get("/v1/books/{book_id}/chapters", dependencies=[Depends(auth)])
    def chapters(book_id: str, revision: str | None = None, cursor: str | None = None, limit: int = 32, db: Store = Depends(store)):
        row = db.book_metadata(book_id)
        if not row: raise HTTPException(404, detail=_error("NOT_FOUND", "Book is not cached", request_id="chapters"))
        if revision is not None and revision != row["directory_revision"]: raise HTTPException(409, detail=_error("SNAPSHOT_EXPIRED", "Directory revision changed", request_id="chapters"))
        offset = _cursor_decode(cursor, book_id, row["directory_revision"]); limit = max(1,min(limit,32)); page = db.chapter_page(book_id,offset,limit+1)
        more=len(page)>limit; page=page[:limit]
        return {"schema":1,"book_id":book_id,"revision":row["directory_revision"],"checked_at":row["checked_at"],"items":[dict(c) for c in page],"next_cursor":_cursor_encode(offset+limit,book_id,row["directory_revision"]) if more else None,"stale":False}

    @app.post("/v1/books/{book_id}/refresh", dependencies=[Depends(auth)])
    def refresh(book_id: str, db: Store = Depends(store), p=Depends(active_provider), gate=Depends(provider_gate), jobs: JobRunner = Depends(runner)):
        if not db.book_metadata(book_id): raise HTTPException(404, detail=_error("NOT_FOUND", "Book is not cached", request_id="refresh"))
        return _submit_job(jobs,"refresh",book_id,lambda publish: _refresh(db,gate,book_id))

    @app.post("/v1/books/{book_id}/prepare", dependencies=[Depends(auth)])
    def prepare(book_id: str, payload: PrepareRequest, db: Store = Depends(store), p=Depends(active_provider), gate=Depends(provider_gate), jobs: JobRunner = Depends(runner)):
        if not db.book_metadata(book_id): raise HTTPException(404, detail=_error("NOT_FOUND", "Book is not cached", request_id="prepare"))
        target = db.chapter(book_id,payload.chapter_id)
        if not target: raise HTTPException(404, detail=_error("NOT_FOUND", "Chapter is not in the current directory", request_id="prepare"))
        batch = db.chapter_batch(book_id,target["ordinal"],9)
        cached = []
        missing = []
        for c in batch:
            art = db.latest_artifact(book_id,c["chapter_id"])
            if art and db.artifact(art["digest"]): cached.append(_descriptor(book_id,c["chapter_id"],art["content_revision"],art["digest"],art["bytes"],art["text_bytes"],c["ordinal"],c["title"]))
            else: missing.append(c)
        if not missing: return {"schema":1,"state":"ready","artifacts":[a.model_dump() for a in cached]}
        return _submit_job(jobs,"prepare",book_id,lambda publish: _prepare(db,gate,book_id,batch,cached,payload.chapter_id,publish,min(settings.max_artifact_bytes,512*1024)), initial=[a.model_dump() for a in cached], identity=payload.chapter_id)

    @app.get("/v1/jobs/{job_id}", dependencies=[Depends(auth)])
    def job_status(job_id: str, jobs: JobRunner = Depends(runner)):
        row = jobs.get(job_id)
        if not row: raise HTTPException(404, detail=_error("NOT_FOUND", "Job not found", request_id="job"))
        return {"schema":1,"job_id":row["job_id"],"kind":row["kind"],"book_id":row["book_id"],"state":row["state"],"result":json.loads(row["result"]),"error":json.loads(row["error"]) if row["error"] else None,"created_at":row["created_at"],"updated_at":row["updated_at"]}

    @app.get("/v1/artifacts/{digest}.epub", dependencies=[Depends(auth)])
    def artifact(digest: str, if_none_match: str | None = Header(default=None), db: Store = Depends(store)):
        path = db.artifact(digest)
        if not path: raise HTTPException(404, detail=_error("NOT_FOUND", "Artifact not found", request_id="artifact"))
        etag = f'"{digest}"'
        if if_none_match == etag: return Response(status_code=304, headers={"ETag":etag})
        if sha256(path.read_bytes()).hexdigest() != digest: raise HTTPException(500, detail=_error("ARTIFACT_CORRUPT", "Stored artifact failed integrity validation", request_id="artifact"))
        return FileResponse(path, media_type="application/epub+zip", headers={"ETag":etag,"Cache-Control":"public, immutable"})

    @app.put("/v1/progress/{book_id}", dependencies=[Depends(auth)])
    def progress(book_id: str, payload: Progress, db: Store = Depends(store)):
        if payload.book_id != book_id: raise HTTPException(400, detail=_error("INVALID_PROGRESS", "Book ID does not match URL", request_id="progress"))
        seq, applied = db.save_progress(payload.device_id,book_id,payload.sequence,payload.model_dump(mode="json", by_alias=True))
        return {"schema":1,"accepted_sequence":seq,"applied":applied}

    return app


def _make_provider(settings):
    if settings.provider == "disabled": return DisabledProvider()
    if settings.provider == "fanqie-api" and settings.provider_url: return FanqieApiProvider(settings.provider_url,settings.provider_token)
    if settings.provider == "fanqie-api": return DisabledProvider()
    return FixtureProvider()


def _error(code, message, request_id, retryable=False, cached=False):
    return {"code":code,"retryable":retryable,"message":str(message)[:256],"request_id":request_id,"cached_available":cached}


def _http_code(status): return {401:"DEVICE_UNAUTHORIZED",403:"CONTENT_UNAVAILABLE",404:"NOT_FOUND",409:"SNAPSHOT_EXPIRED",413:"LIMIT_EXCEEDED",429:"RATE_LIMITED",507:"STORAGE_FULL"}.get(status,"REQUEST_FAILED")


def _approved_provider_ref(value: str) -> str:
    value=value.strip()
    if re.fullmatch(r"(?:fanqie:)?[0-9]{1,64}",value): return "fanqie:"+value.removeprefix("fanqie:")
    parsed=urlparse(value)
    if parsed.scheme in ("http","https") and parsed.hostname in ("fanqienovel.com","www.fanqienovel.com"):
        match=re.fullmatch(r"/page/(\d+)",parsed.path)
        if match: return "fanqie:"+match.group(1)
    if value in ("fixture:demo","demo"): return "fixture:demo"
    raise HTTPException(400,detail=_error("INVALID_IMPORT","Use a Fanqie book ID/link or fixture:demo",request_id="import"))


def _directory_revision(book: Book):
    raw="\n".join(f"{c.chapter_id}\0{c.ordinal}\0{c.title}" for c in book.chapters).encode()
    return sha256(raw).hexdigest()


def _cursor_encode(offset, book_id, revision): return base64.urlsafe_b64encode(json.dumps({"o":offset,"b":book_id,"r":revision},separators=(",",":")).encode()).decode().rstrip("=")
def _cursor_decode(value, book_id, revision):
    if not value:return 0
    try:
        payload=json.loads(base64.urlsafe_b64decode(value+"="*((4-len(value)%4)%4)))
        if payload.get("b") != book_id: raise ValueError()
        if payload.get("r") != revision: raise HTTPException(409,detail=_error("SNAPSHOT_EXPIRED","Snapshot changed; restart paging",request_id="cursor"))
        result=int(payload["o"])
        if result < 0 or result > 100000: raise ValueError()
        return result
    except HTTPException: raise
    except Exception: raise HTTPException(400,detail=_error("INVALID_CURSOR","Invalid cursor",request_id="cursor"))


def _canonical(title,text):
    # Keep hash and packaged canonicalization identical.
    from .packager import canonical_revision
    return canonical_revision(title,text)

def _text_revision(title,normalized): return _canonical(title,normalized)[0]


def _descriptor(book_id,chapter_id,revision,digest,size,text_bytes,ordinal=0,title=""):
    return ArtifactDescriptor(book_id=book_id,chapter_id=chapter_id,ordinal=ordinal,title=title,content_revision=revision,artifact_sha256=digest,artifact_bytes=size,text_bytes=text_bytes,path=f"/v1/artifacts/{digest}.epub")


def _prepare(db,gate,book_id,batch,cached,requested_chapter_id,publish,max_artifact_bytes):
    book_row=db.book_metadata(book_id); out=list(cached)
    publish(sorted(out,key=lambda d:d.ordinal))
    for summary in batch:
        if any(d.chapter_id == summary["chapter_id"] for d in out): continue
        try:
            ctext=db.get_chapter_text(book_id,summary["chapter_id"])
            if not ctext:
                content=gate.call("get_chapter",book_id,summary["chapter_id"])
                text=normalize_text(content.text)
                encoded=text.encode("utf-8")
                if not encoded or len(encoded)>TEXT_LIMIT: raise ProviderError("UPSTREAM_INVALID_CONTENT","Chapter text is empty or exceeds 256 KiB")
                title=validate_utf8_bytes(content.title or summary["title"],256,"chapter title")
                db.put_chapter_text(book_id,summary["chapter_id"],title,text)
            else: text,title=ctext["text"],ctext["title"]
            revision,normalized,text_bytes=_canonical(title,text)
            existing=db.artifact_row(book_id,summary["chapter_id"],revision)
            if existing and db.artifact(existing["digest"]):
                descriptor=_descriptor(book_id,summary["chapter_id"],revision,existing["digest"],existing["bytes"],existing["text_bytes"],summary["ordinal"],title)
            else:
                data,revision,digest,text_bytes=package_chapter(book_id,summary["chapter_id"],book_row["title"],title,normalized)
                if len(data)>max_artifact_bytes: raise ProviderError("LIMIT_EXCEEDED","Artifact exceeds configured size limit")
                db.put_artifact(book_id,summary["chapter_id"],revision,data,digest,text_bytes)
                descriptor=_descriptor(book_id,summary["chapter_id"],revision,digest,len(data),text_bytes,summary["ordinal"],title)
            out.append(descriptor)
            publish(sorted(out,key=lambda d:d.ordinal))
        except Exception as exc:
            if summary["chapter_id"] == requested_chapter_id:
                if isinstance(exc,OSError): raise ProviderError("STORAGE_FULL","Host cache quota is exhausted") from exc
                if isinstance(exc,ValueError): raise ProviderError("UPSTREAM_INVALID_CONTENT","Chapter could not be packaged safely") from exc
                raise
            # Later prefetch is best-effort; the requested artifact remains a successful partial result.
            continue
    return out


def _validate_directory_extension(db, book):
    existing = db.get_book(book.book_id)
    if existing:
        old_ids = [chapter["chapter_id"] for chapter in existing[1]]
        new_ids = [chapter.chapter_id for chapter in book.chapters]
        if new_ids[:len(old_ids)] != old_ids:
            raise ProviderError("UPSTREAM_DIRECTORY_CHANGED", "Cached directory is not an append-only prefix; retained the previous snapshot")


def _refresh(db,gate,book_id):
    book = gate.call("get_book",book_id)
    if book.book_id != book_id:
        raise ProviderError("UPSTREAM_INVALID_CONTENT", "Provider returned a different book identity")
    _validate_directory_extension(db, book)
    revision = _directory_revision(book)
    db.upsert_book(book,revision)
    return []


def _submit_job(jobs,kind,book_id,function,initial=None,identity=None):
    try: job_id,created=jobs.submit(kind,book_id,function,identity)
    except RuntimeError: raise HTTPException(409,detail=_error("JOB_BUSY","A different operation is still running for this book",request_id="job",retryable=True))
    except OverflowError: raise HTTPException(503,detail=_error("QUEUE_FULL","Preparation queue is full",request_id="queue",retryable=True))
    row=jobs.get(job_id)
    if not created and row and row["state"]=="succeeded":
        return {"schema":1,"state":"ready","artifacts":json.loads(row["result"])}
    return JSONResponse(status_code=202,content={"schema":1,"state":"preparing","job_id":job_id,"artifacts":initial or []})


def _instance_id(data_dir):
    path=Path(data_dir)/"instance-id"
    if not path.exists(): path.write_text(secrets.token_hex(16),encoding="ascii")
    return path.read_text(encoding="ascii").strip()


app=create_app()
