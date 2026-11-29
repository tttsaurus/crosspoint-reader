#!/usr/bin/env python3
"""Measure Source Han opening and font switches on an isolated simulator SD.

Build the simulator first. Use the same font files, host and simulator build flags
for each binary compared. Cold means no application layout cache, not a cold OS
file cache. No files on the normal simulator SD or physical reader are changed.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]


def make_book(path):
    text = ''.join(chr(cp) for cp in range(0x4E00, 0x4E00 + 600))
    paragraphs = ''.join(f'<p>{text}。中文阅读速度测试。</p>' for _ in range(12))
    files = {
        'mimetype': 'application/epub+zip',
        'META-INF/container.xml': '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
        '<rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/>'
        '</rootfiles></container>',
        'OEBPS/content.opf': '<package version="2.0" unique-identifier="id" xmlns="http://www.idpf.org/2007/opf">'
        '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Font benchmark</dc:title>'
        '<dc:language>zh</dc:language><dc:identifier id="id">font-benchmark-v1</dc:identifier></metadata>'
        '<manifest><item id="ch" href="ch.xhtml" media-type="application/xhtml+xml"/></manifest>'
        '<spine><itemref idref="ch"/></spine></package>',
        'OEBPS/ch.xhtml': '<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Benchmark</title></head>'
        f'<body><h1>字体测试</h1>{paragraphs}<p><b>{text[:80]}</b><i>{text[80:160]}</i></p></body></html>',
    }
    with zipfile.ZipFile(path, 'w', compression=zipfile.ZIP_DEFLATED) as book:
        for name, content in files.items():
            entry = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            book.writestr(entry, content.encode(), compress_type=(zipfile.ZIP_STORED if name == 'mimetype'
                                                                else zipfile.ZIP_DEFLATED))


def measure(binary, sd, out, case):
    state = sd / '.crosspoint'
    (state / 'state.json').write_text(json.dumps({
        'openEpubPath': '/books/bench.epub', 'lastSleepFromReader': True,
        'showBootScreen': False, 'readerActivityLoadCount': 0,
    }))
    for progress in state.glob('epub_*/progress.bin'):
        progress.unlink()
    shot = out.with_suffix('.bmp')
    if case == 'switch':
        # The isolated card sorts BitmapBench before SourceHanHW.
        events = ('0:WAIT:Rendered page in;800:CONFIRM;900:WAIT:Entering activity: EpubReaderMenu;'
                  '400:UP;800:CONFIRM;900:WAIT:Entering activity: TextSettings;'
                  '600:DOWN;900:DOWN;1300:CONFIRM;1400:WAIT:Loaded TTF font: SourceHanHW;'
                  f'600:SHOT:{shot};900:BACK;1300:BACK;1400:WAIT:Rendered page in;900:QUIT')
    else:
        events = ('0:WAIT:Rendered page in;800:DOWN;900:WAIT:Rendered page in;'
                  f'800:DOWN;900:WAIT:Rendered page in;800:SHOT:{shot};900:QUIT')
    env = os.environ.copy()
    env.update(SDL_VIDEODRIVER='dummy', SDL_RENDER_DRIVER='software', CROSSPOINT_SIM_SD=str(sd),
               CROSSPOINT_SIM_INPUT_SCRIPT=events, CROSSPOINT_SIM_WAIT_TIMEOUT_MS='20000')
    env.pop('CROSSPOINT_SIM_SCREENSHOTS', None)
    env.pop('CROSSPOINT_SIM_SCREEN_TEXT', None)
    with out.with_suffix('.log').open('w') as log:
        result = subprocess.run([str(binary)], cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=90)
    content = out.with_suffix('.log').read_text()
    if result.returncode or 'WAIT timed out' in content or not shot.is_file():
        raise RuntimeError(f'Simulator benchmark failed: {out.with_suffix(".log")}')
    pages = re.findall(r'^\[(\d+)\].*\[ERS\] Rendered page in (\d+)ms', content, re.M)
    loaded = re.findall(r'^\[(\d+)\].*Loaded TTF font: .* @ (\d+)pt', content, re.M)
    streaming = re.findall(r'^\[(\d+)\].*Streaming TTF', content, re.M)
    reader = re.search(r'^\[(\d+)\].*Entering activity: EpubReader$', content, re.M)
    if not pages or not loaded or not streaming or not reader:
        raise RuntimeError(f'Missing timings: {out}')
    row = {'case': case, 'font_load_ms': int(loaded[0][0]) - int(streaming[0]),
           'boot_to_page_ms': int(pages[0][0]),
           'reader_to_page_ms': int(pages[0][0]) - int(reader[1]),
           'first_render_ms': int(pages[0][1]),
           'page_turn_ms': [int(ms) for _, ms in pages[1:]],
           'screenshot_sha256': hashlib.sha256(shot.read_bytes()).hexdigest()}
    if case == 'switch':
        ready = re.search(r'^\[(\d+)\].*\[GFX\] Time =', content[content.index('Loaded TTF font:'):], re.M)
        if not ready:
            raise RuntimeError(f'Font preview did not finish: {out}')
        row['switch_load_and_preview_ms'] = int(ready[1]) - int(streaming[0])
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, default=ROOT / '.pio/build/simulator_x4c_serial/program')
    parser.add_argument('--fonts', type=Path, default=ROOT / 'fs_/.fonts', help='Directory with SourceHanHW.ttf and ArkPixelUI')
    parser.add_argument('--runs', type=int, default=3)
    parser.add_argument('--output', type=Path, required=True, help='New result directory')
    args = parser.parse_args()
    if args.runs < 1:
        parser.error('--runs must be positive')
    binary, fonts, output = args.binary.resolve(), args.fonts.resolve(), args.output.resolve()
    if not binary.is_file() or not (fonts / 'SourceHanHW.ttf').is_file() or not (fonts / 'ArkPixelUI').is_dir():
        parser.error('Build the simulator and install the reader/UI fonts first; see docs/pixel-ui.md')
    output.mkdir(parents=True, exist_ok=False)
    rows = []
    for run in range(args.runs):
        with tempfile.TemporaryDirectory(prefix='font-bench-') as directory:
            sd = Path(directory)
            card_fonts = sd / '.fonts'
            card_fonts.mkdir()
            (card_fonts / 'SourceHanHW.ttf').symlink_to(fonts / 'SourceHanHW.ttf')
            (card_fonts / 'ArkPixelUI').symlink_to(fonts / 'ArkPixelUI', target_is_directory=True)
            bitmap = card_fonts / 'BitmapBench'
            bitmap.mkdir()
            (bitmap / 'BitmapBench_12.cpfont').symlink_to(fonts / 'ArkPixelUI/ArkPixelUI_12.cpfont')
            (sd / 'books').mkdir()
            make_book(sd / 'books/bench.epub')
            state = sd / '.crosspoint'
            state.mkdir()
            (state / 'settings.json').write_text(json.dumps({
                'sdFontFamilyName': 'SourceHanHW', 'uiFontFamilyName': 'ArkPixelUI',
                'fontSize': 14, 'publisherFonts': 0, 'language': 'EN', 'sleepTimeoutMinutes': 60,
                'orientation': 0, 'textAntiAliasing': 1,
            }))
            for case in ('cold', 'warm', 'switch'):
                if case == 'switch':
                    settings = json.loads((state / 'settings.json').read_text())
                    settings['sdFontFamilyName'] = 'BitmapBench'
                    settings['fontSize'] = 12
                    (state / 'settings.json').write_text(json.dumps(settings))
                row = measure(binary, sd, output / f'{run + 1}-{case}', case)
                rows.append(row)
                print(json.dumps(row), flush=True)
    summary = {case: {key: statistics.median(r[key] for r in rows if r['case'] == case)
                      for key in ('font_load_ms', 'boot_to_page_ms', 'reader_to_page_ms', 'first_render_ms')}
               for case in ('cold', 'warm', 'switch')}
    report = {'binary_sha256': hashlib.sha256(binary.read_bytes()).hexdigest(),
              'font_sha256': hashlib.sha256((fonts / 'SourceHanHW.ttf').read_bytes()).hexdigest(),
              'rows': rows, 'median_ms': summary}
    (output / 'results.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(summary, indent=2))


if __name__ == '__main__':
    main()
