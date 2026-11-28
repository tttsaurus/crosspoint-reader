"""Keep the optional reader's strings and language out of stock firmware."""
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
import sys
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'scripts'))
from gen_i18n import main


class SerialI18nTest(unittest.TestCase):
    def test_generated_feature_gate(self):
        for enabled in (False, True):
            with self.subTest(enabled=enabled), tempfile.TemporaryDirectory() as output, redirect_stdout(StringIO()):
                main(str(ROOT / 'lib/I18n/translations'), output, [str(ROOT / 'src'), str(ROOT / 'lib')], True, serial_reader=enabled)
                keys = (Path(output) / 'I18nKeys.h').read_text()
                strings = (Path(output) / 'I18nStrings.cpp').read_text()
                self.assertEqual('STR_SERIAL_SYNC_SHELF' in keys, enabled)
                self.assertEqual('ZH_CN' in keys, enabled)
                self.assertEqual('Sync shelf' in strings, enabled)


if __name__ == '__main__': unittest.main()
