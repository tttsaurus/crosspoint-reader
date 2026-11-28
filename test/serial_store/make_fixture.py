"""Generate the device-test fixture using the production host packager."""
import pathlib
import sys
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / 'server'))
from serial_server.packager import package_chapter
pathlib.Path(sys.argv[1]).write_bytes(package_chapter('fixture:demo', '1', 'Book', 'Chapter one', '中文 & < >\n\nA literal https://example.com link in the story.')[0])
