"""Prepare a host-only simulator copy without editing the sibling checkout."""
from pathlib import Path
import subprocess

PIN = '74a116dd12a8101abeb198bdcf9c531b2c38bb43'


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError('Simulator storage adapter anchor changed; review against the firmware HAL')
    return text.replace(old, new, 1)


def prepare(root):
    upstream = root.parent / 'crosspoint-simulator'
    revision = subprocess.check_output(['git', '-C', str(upstream), 'rev-parse', 'HEAD'], text=True).strip()
    if revision != PIN:
        raise RuntimeError(f'Simulator revision {revision} differs from the expected setup pin {PIN}')
    target = root / '.cache/simulator/library'
    paths = list((upstream / 'src').rglob('*'))
    paths += [upstream / name for name in (
        'library.json', 'run_simulator.py', 'run_simulator_project.py', 'LICENSE')]
    for source in paths:
        if not source.is_file():
            continue
        relative = source.relative_to(upstream)
        data = source.read_bytes()
        if relative == Path('src/HalStorage.h'):
            text = data.decode()
            text = replace_once(text, '#pragma once', '#pragma once\n#include "' + str(root / 'lib/hal/FileWriteBudget.h') + '"')
            text = replace_once(text, '  std::unique_ptr<Impl> impl;', '  std::unique_ptr<Impl> impl;\n  FileWriteBudget writeBudget;')
            text = replace_once(text, '  bool sync();', '''  void setWriteLimit(uint32_t bytes) { writeBudget.set(bytes); }
  bool writeLimitReached() const { return writeBudget.wasRejected(); }
  bool sync();''')
            data = text.encode()
        elif relative == Path('src/HalStorage.cpp'):
            text = data.decode()
            text = replace_once(text, '  ssize_t n = ::write(impl->fd, buf, count);', '''  if (!writeBudget.admit(position(), count)) return 0;
  ssize_t n = ::write(impl->fd, buf, count);''')
            text = replace_once(text, '''size_t HalFile::write(uint8_t b) {
  if (!impl || impl->fd < 0)
    return 0;
  return (::write(impl->fd, &b, 1) == 1) ? 1 : 0;
}''', '''size_t HalFile::write(uint8_t b) { return write(&b, 1); }''')
            text = replace_once(text, 'HalFile::HalFile(HalFile &&other) : impl(std::move(other.impl)) {}',
                                'HalFile::HalFile(HalFile &&other) : impl(std::move(other.impl)), writeBudget(other.writeBudget) {}')
            text = replace_once(text, '    impl = std::move(other.impl);', '    impl = std::move(other.impl);\n    writeBudget = other.writeBudget;')
            data = text.encode()
        elif relative == Path('src/HalDisplay.cpp'):
            # The compositor can settle drawable scaling after the first frame.
            text = data.decode()
            text = replace_once(text, '#include <cstdlib>', '#include <cstdlib>\n#include <cmath>')
            text = replace_once(text,
                                '// CROSSPOINT_SIM_WINDOW_SCALE (e.g. 1.5, 2) enlarges only the OS window; the\n'
                                '// logical size stays at panel pixels, so rendering, touch and screenshots are\n'
                                '// unaffected. Invalid or out-of-range values fall back to 1.',
                                '// CROSSPOINT_SIM_WINDOW_SCALE selects an integer zoom in physical pixels.\n'
                                '// Panel geometry and input coordinates remain unchanged.')
            text = replace_once(text,
                                '  return std::max(1, static_cast<int>(logical * windowScale() + 0.5f));',
                                '  return logical * std::max(1, static_cast<int>(windowScale() + 0.5f));')
            text = replace_once(text,
                                '  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");',
                                '  SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");')
            logical_size = '  SDL_RenderSetLogicalSize(sdl_renderer, winW, winH);'
            if text.count(logical_size) != 2:
                raise RuntimeError('Simulator display geometry anchors changed')
            text = text.replace(logical_size, logical_size + '\n  SDL_RenderSetIntegerScale(sdl_renderer, SDL_TRUE);')
            text = replace_once(text, 'HalDisplay::HalDisplay() {}', '''// Fit the window to whole physical panel pixels after HiDPI negotiation.
static void fitPixelWindow() {
  int winW = 0, winH = 0, outW = 0, outH = 0;
  SDL_GetWindowSize(window, &winW, &winH);
  if (winW <= 0 || winH <= 0 ||
      SDL_GetRendererOutputSize(sdl_renderer, &outW, &outH) != 0 || outW <= 0 || outH <= 0)
    return;
#if SDL_VERSION_ATLEAST(2, 26, 0)
  // SDL2-compat updates window pixels before its software renderer catches up.
  int pixelW = 0, pixelH = 0;
  SDL_GetWindowSizeInPixels(window, &pixelW, &pixelH);
  if (pixelW != outW || pixelH != outH)
    return;
#endif
  const int desiredW = scaledSize(currentWindowWidth);
  const int desiredH = scaledSize(currentWindowHeight);
  // Wait for a new drawable size before retrying an asynchronous resize.
  static int checkedW = 0, checkedH = 0, checkedTargetW = 0, checkedTargetH = 0;
  if (outW == checkedW && outH == checkedH && desiredW == checkedTargetW && desiredH == checkedTargetH)
    return;
  checkedW = outW;
  checkedH = outH;
  checkedTargetW = desiredW;
  checkedTargetH = desiredH;
  const int nextW = static_cast<int>(std::ceil(static_cast<double>(winW) * desiredW / outW));
  const int nextH = static_cast<int>(std::ceil(static_cast<double>(winH) * desiredH / outH));
  if (nextW != winW || nextH != winH) {
    SDL_SetWindowSize(window, nextW, nextH);
    pendingPresent.store(true);
  }
}

HalDisplay::HalDisplay() {}''')
            text = replace_once(text, '  applyWindowGeometryIfNeeded(orientation);',
                                '  applyWindowGeometryIfNeeded(orientation);\n  fitPixelWindow();')
            text = replace_once(text,
                                '  // Linear filtering: Bayer-dithered pixels average to correct gray at scaled\n'
                                '  // sizes rather than showing harsh black/white patterns.',
                                '  // Preserve panel pixels; desktop scaling must not smooth bitmap fonts.')
            text = replace_once(text, 'static std::atomic<bool> pendingPresent{false};',
                                'static std::atomic<bool> pendingPresent{false};\n'
                                'void simulatorRequestPresent() { pendingPresent.store(true); }')
            text = replace_once(text, '  const bool screenshotDue = hasDueScreenshot();',
                                '  static int lastOutputWidth = 0, lastOutputHeight = 0;\n'
                                '  int outputWidth = 0, outputHeight = 0;\n'
                                '  if (sdl_renderer && SDL_GetRendererOutputSize(sdl_renderer, &outputWidth, &outputHeight) == 0 &&\n'
                                '      (outputWidth != lastOutputWidth || outputHeight != lastOutputHeight)) {\n'
                                '    lastOutputWidth = outputWidth;\n'
                                '    lastOutputHeight = outputHeight;\n'
                                '    pendingPresent.store(true);\n'
                                '  }\n'
                                '  const bool screenshotDue = hasDueScreenshot();')
            data = text.encode()
        elif relative == Path('src/HalGPIO.cpp'):
            text = data.decode()
            text = replace_once(text, '#include "HalDisplay.h"',
                                '#include "HalDisplay.h"\nvoid simulatorRequestPresent();')
            text = replace_once(text, '    } else if (e.type == SDL_KEYDOWN && !e.key.repeat) {',
                                '    } else if (e.type == SDL_WINDOWEVENT) {\n'
                                '      switch (e.window.event) {\n'
                                '        case SDL_WINDOWEVENT_SHOWN:\n'
                                '        case SDL_WINDOWEVENT_EXPOSED:\n'
                                '        case SDL_WINDOWEVENT_RESIZED:\n'
                                '        case SDL_WINDOWEVENT_SIZE_CHANGED:\n'
                                '        case SDL_WINDOWEVENT_DISPLAY_CHANGED:\n'
                                '          simulatorRequestPresent();\n'
                                '          break;\n'
                                '        default:\n'
                                '          break;\n'
                                '      }\n'
                                '    } else if (e.type == SDL_KEYDOWN && !e.key.repeat) {')
            data = text.encode()
        destination = target / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        if not destination.exists() or destination.read_bytes() != data:
            destination.write_bytes(data)
    return target


if __name__ == '__main__':
    print(prepare(Path(__file__).resolve().parents[2]))
