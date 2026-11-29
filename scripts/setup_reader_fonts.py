#!/usr/bin/env python3
"""Install separate Ark Pixel menu and CJK reader fonts on a supplied SD folder."""

import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def replace_file(source, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    descriptor, name = tempfile.mkstemp(prefix='.font-install-', dir=destination.parent)
    temporary = Path(name)
    try:
        with os.fdopen(descriptor, 'wb') as output, source.open('rb') as incoming:
            shutil.copyfileobj(incoming, output)
            output.flush()
            os.fsync(output.fileno())
        os.replace(temporary, destination)
    finally:
        temporary.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ui-font', required=True, type=Path)
    parser.add_argument('--reader-font', required=True, type=Path)
    parser.add_argument('--ui-fallback-font', type=Path,
                        help='Face for missing Chinese menu glyphs (default: reader font)')
    parser.add_argument('--ui-license', type=Path)
    parser.add_argument('--sd', type=Path, default=ROOT / 'fs_')
    args = parser.parse_args()
    if not args.ui_font.is_file() or not args.reader_font.is_file():
        parser.error('Both font files must exist')
    if args.ui_license and not args.ui_license.is_file():
        parser.error('The supplied UI license file must exist')
    if args.ui_fallback_font and not args.ui_fallback_font.is_file():
        parser.error('The supplied UI fallback font must exist')
    from fontTools.ttLib import TTFont
    from fontTools.varLib.instancer import instantiateVariableFont

    sd = args.sd.resolve()
    settings_path = sd / '.crosspoint/settings.json'
    # Parse before installing anything; do not replace an unreadable configuration.
    settings = json.loads(settings_path.read_text()) if settings_path.exists() else {}
    if not isinstance(settings, dict):
        parser.error('Existing settings must be a JSON object')
    timestamp = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S%fZ')
    record_dir = ROOT / '.artifacts/font-setup' / timestamp
    record_dir.mkdir(parents=True, mode=0o700)
    if settings_path.exists():
        backup = record_dir / 'settings-before.json'
        backup.touch(mode=0o600)
        shutil.copyfile(settings_path, backup)
    with tempfile.TemporaryDirectory(prefix='crosspoint-ui-font-') as name:
        work = Path(name)
        font = TTFont(args.ui_font)
        # BMP coverage keeps the interval table within the existing loader's
        # 4096-entry safety limit. Book text uses its separate streaming TTF.
        coverage = {cp for cp in (font.getBestCmap() or {}) if cp <= 0xFFFF}
        from gen_i18n import parse_yaml_file
        chinese = parse_yaml_file(str(ROOT / 'lib/I18n/translations/serial-chinese.yaml'))
        required = {ord(c) for key, value in chinese.items() if key.startswith('STR_')
                    for c in value if not c.isspace()}
        # Supplement Chinese only. Other missing scripts keep the built-in UI fallback.
        missing = {cp for cp in required - coverage if
                   0x3000 <= cp <= 0x303F or 0x3400 <= cp <= 0x9FFF or
                   0xF900 <= cp <= 0xFAFF or 0xFF00 <= cp <= 0xFFEF}
        fallback_path = args.ui_fallback_font or args.reader_font
        if missing:
            with TTFont(fallback_path) as fallback:
                absent = missing - set(fallback.getBestCmap() or {})
            if absent:
                raise ValueError('The UI fallback also lacks Chinese menu glyphs: ' +
                                 ', '.join(f'U+{cp:04X}' for cp in sorted(absent)))
        codepoints = sorted(coverage | missing)
        if not codepoints:
            raise ValueError('The UI font has no Unicode glyph map')
        # Keep the supplied BMP UI glyphs, including CJK; built-in faces remain
        # the firmware's fallback for scripts absent from this font.
        ranges = []
        first = last = codepoints[0]
        for cp in codepoints[1:]:
            if cp == last + 1:
                last = cp
            else:
                ranges.append(f'(0x{first:X}-0x{last:X})')
                first = last = cp
        ranges.append(f'(0x{first:X}-0x{last:X})')
        if 'fvar' in font:
            font = instantiateVariableFont(font, {'wght': 400}, inplace=True)
        font.save(work / 'Regular.ttf')
        font.close()
        command = [
            sys.executable, str(ROOT / 'lib/EpdFont/scripts/fontconvert_sdcard.py'),
            '--regular', str(work / 'Regular.ttf'), '--sizes', '8,10,12',
            '--pixel-grid', '12',
            '--intervals', ','.join(ranges), '--name', 'ArkPixelUI',
            '--output-dir', str(work / 'ArkPixelUI'),
        ]
        if missing:
            print(f'Supplementing {len(missing)} missing menu glyphs from {fallback_path}', flush=True)
            command.extend(['--fallback-regular', str(fallback_path.resolve())])
        subprocess.run(command, check=True)
        generated = sorted((work / 'ArkPixelUI').glob('*.cpfont'))
        if len(generated) != 3:
            raise ValueError('Expected all three menu font sizes before installation')
        for source in generated:
            with source.open('rb') as incoming:
                header = incoming.read(64)
            style, intervals, glyphs, _, _, _, left, right, *_ = struct.unpack_from(
                '<B3xIIBhhHHBBBII', header, 32)
            if style != 0 or intervals > 4096 or glyphs > 65536 or left > 4096 or right > 4096:
                raise ValueError(f'{source.name} exceeds the firmware font loader limits')
        for source in generated:
            replace_file(source, sd / '.fonts/ArkPixelUI' / source.name)
    if args.ui_license:
        replace_file(args.ui_license, sd / '.fonts/ArkPixelUI/OFL.txt')
    replace_file(args.reader_font, sd / '.fonts/SourceHanHW.ttf')
    settings.update(uiFontFamilyName='ArkPixelUI', sdFontFamilyName='SourceHanHW', publisherFonts=0)
    settings_path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix='.settings-font-', dir=settings_path.parent)
    try:
        with os.fdopen(descriptor, 'w') as output:
            json.dump(settings, output, ensure_ascii=False, indent=2)
            output.write('\n')
            output.flush()
            os.fsync(output.fileno())
        os.replace(temporary, settings_path)
    finally:
        Path(temporary).unlink(missing_ok=True)
    sources = [args.ui_font, args.reader_font]
    if args.ui_fallback_font:
        sources.append(args.ui_fallback_font)
    record = {str(source): hashlib.sha256(source.read_bytes()).hexdigest() for source in sources}
    (record_dir / 'font-sources.json').write_text(json.dumps(record, indent=2) + '\n')
    print(f'Installed ArkPixelUI menus and SourceHanHW reading font in {sd}')
    print(f'Previous settings and source hashes: {record_dir}')


if __name__ == '__main__':
    try:
        main()
    except subprocess.CalledProcessError as exc:
        print(f'Font converter failed with exit status {exc.returncode}', file=sys.stderr)
        sys.exit(1)
    except (OSError, ValueError, ImportError) as exc:
        print(f'Font setup failed: {exc}', file=sys.stderr)
        sys.exit(1)
