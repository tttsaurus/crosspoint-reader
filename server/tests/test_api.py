from fastapi.testclient import TestClient
import time

from serial_server.app import create_app
from serial_server.config import Settings
from serial_server.providers.fixture import FixtureProvider
from serial_server.store import Store


def test_fixture_import_prepare_and_artifact(tmp_path):
    settings = Settings(data_dir=tmp_path)
    store = Store(tmp_path, settings.max_cache_bytes)
    token = store.create_token("test")
    with TestClient(create_app(settings, FixtureProvider())) as client:
        headers = {"Authorization": f"Bearer {token}"}
        assert client.get("/v1/capabilities", headers=headers).status_code == 200
        imported = client.post("/v1/imports", headers=headers, json={"provider_ref":"fixture:demo"})
        assert imported.status_code == 200
        result = client.post("/v1/books/fixture:demo/prepare", headers=headers, json={"chapter_id":"1"})
        assert result.status_code == 202
        job_id = result.json()["job_id"]
        for _ in range(30):
            job = client.get(f"/v1/jobs/{job_id}", headers=headers).json()
            if job["result"]: break
            time.sleep(0.1)
        assert job["state"] in ("running", "succeeded")
        descriptor = job["result"][0]
        assert descriptor["chapter_id"] == "1"
        downloaded = client.get(descriptor["path"], headers=headers)
        assert downloaded.status_code == 200
        assert len(downloaded.content) == descriptor["artifact_bytes"]
