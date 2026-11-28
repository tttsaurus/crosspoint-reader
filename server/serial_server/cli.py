import argparse
import getpass
from .config import Settings
from .store import Store


def main():
    parser = argparse.ArgumentParser(prog="serial-server")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("serve", help="run the API")
    pair = sub.add_parser("pair", help="create and display a device token once")
    pair.add_argument("--label", default="X4 Classic")
    revoke = sub.add_parser("revoke", help="revoke a device token")
    args = parser.parse_args()
    settings = Settings.from_env()
    settings.data_dir.mkdir(parents=True, exist_ok=True)
    store = Store(settings.data_dir, settings.max_cache_bytes)
    if args.command == "pair":
        print(store.create_token(args.label))
    elif args.command == "revoke":
        token = getpass.getpass("Device token to revoke: ")
        if not store.revoke_token(token):
            raise SystemExit("Token not found")
        print("Token revoked")
    else:
        import uvicorn
        uvicorn.run("serial_server.app:app", host=settings.bind_host, port=settings.port, workers=1)


if __name__ == "__main__":
    main()
