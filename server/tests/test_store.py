from serial_server.store import Store


def test_pairing_token_is_hashed_and_revocable(tmp_path):
    store = Store(tmp_path, 1024 * 1024)
    token = store.create_token("test device")
    assert store.valid_token(token)
    assert store.revoke_token(token)
    assert not store.valid_token(token)


def test_progress_is_monotonic(tmp_path):
    store = Store(tmp_path, 1024 * 1024)
    payload = {"sequence": 8}
    assert store.save_progress("device", "book", 8, payload) == (8, True)
    assert store.save_progress("device", "book", 7, {"sequence": 7}) == (8, False)
