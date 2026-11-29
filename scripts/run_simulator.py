#!/usr/bin/env python3
"""Build and run the locally configured X4 Classic desktop simulator."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-only', action='store_true')
    parser.add_argument('--no-build', action='store_true')
    parser.add_argument('--smoke', action='store_true', help='Use a temporary SD, capture Home, then exit')
    parser.add_argument('--headless', action='store_true', help='Use SDL dummy video and software rendering')
    parser.add_argument('--sd', type=Path, help='Simulated SD directory (default: fs_)')
    args = parser.parse_args()
    if args.build_only and (args.no_build or args.smoke):
        parser.error('--build-only cannot be combined with --no-build or --smoke')
    if args.smoke and args.sd:
        parser.error('--smoke uses a disposable SD; omit --sd')
    if not (ROOT / 'platformio.local.ini').exists():
        parser.error('Missing platformio.local.ini; see docs/simulator.md')

    env = os.environ.copy()
    env.setdefault('PLATFORMIO_CORE_DIR', str(ROOT / '.cache/platformio'))
    env.setdefault('CCACHE_DIR', str(ROOT / '.cache/simulator/ccache'))
    # SDL2-compat's accelerated renderer crops this Wayland HiDPI desktop.
    if sys.platform.startswith('linux') and env.get('WAYLAND_DISPLAY'):
        env.setdefault('SDL_RENDER_DRIVER', 'software')
    if args.headless:
        env['SDL_VIDEODRIVER'] = 'dummy'
        env['SDL_RENDER_DRIVER'] = 'software'
    target = 'simulator_x4c_serial'
    binary = ROOT / '.pio/build' / target / 'program'
    if not args.no_build:
        prepared = subprocess.run([sys.executable, str(ROOT / 'scripts/simulator/prepare.py')], cwd=ROOT)
        if prepared.returncode:
            return prepared.returncode
        pio = ROOT / '.venv/bin/pio'
        executable = str(pio) if pio.is_file() else shutil.which('pio')
        if not executable:
            parser.error('PlatformIO is not installed')
        result = subprocess.run([executable, 'run', '-e', target], cwd=ROOT, env=env)
        if result.returncode:
            return result.returncode
    if args.build_only:
        return 0
    if not binary.is_file():
        parser.error('Simulator binary is missing; run without --no-build')
    if args.sd:
        sd = args.sd.resolve()
        sd.mkdir(parents=True, exist_ok=True)
        env['CROSSPOINT_SIM_SD'] = str(sd)
    if args.smoke:
        artifacts = ROOT / '.artifacts/simulator'
        artifacts.mkdir(parents=True, exist_ok=True)
        artifacts = Path(tempfile.mkdtemp(prefix="smoke-", dir=artifacts))
        with tempfile.TemporaryDirectory(prefix='crosspoint-sim-') as sd:
            env['CROSSPOINT_SIM_SD'] = sd
            env['CROSSPOINT_SIM_INPUT_SCRIPT'] = (
                f'0:WAIT:Entering activity: Home;1200:SHOT:{artifacts / "home.bmp"};1600:QUIT'
            )
            env['CROSSPOINT_SIM_SCREENSHOTS'] = ''
            env['CROSSPOINT_SIM_SCREEN_TEXT'] = '1'
            result = subprocess.run([str(binary)], cwd=ROOT, env=env, timeout=45)
            if result.returncode == 0 and not (artifacts / 'home.bmp').is_file():
                print('Smoke run produced no screenshot', file=sys.stderr)
                return 1
            print(f'Smoke artifacts: {artifacts}')
            return result.returncode
    return subprocess.run([str(binary)], cwd=ROOT, env=env).returncode


if __name__ == '__main__':
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
    except (OSError, subprocess.TimeoutExpired) as exc:
        print(f'Simulator failed: {exc}', file=sys.stderr)
        sys.exit(1)
