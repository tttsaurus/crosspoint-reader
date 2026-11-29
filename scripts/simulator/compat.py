"""Host-only build adapters; loaded by platformio.local.ini."""
Import("env")
from pathlib import Path
import sys

root = Path(env.subst("$PROJECT_DIR"))
sys.path.insert(0, str(root / "scripts/simulator"))
from prepare import prepare
simulator = prepare(root)
env.Append(CFLAGS=["-std=gnu17"])
# Match the firmware's vector-font rasterizer for visual and timing checks.
env.Append(CPPDEFINES=[("FREEINK_FONT_ENABLE_AUTOHINT", 1), ("FREEINK_FONT_ENABLE_CFF", 1)])
# AnimatedGIF uses millis()/delay() even in its non-Arduino build.
env.Append(CXXFLAGS=["-include", str(root / "scripts/simulator/include/compat.h")])
env.Prepend(CCFLAGS=["-I" + str(root / "scripts/simulator/include"),
                     "-I" + str(simulator / "src")])
env.Prepend(CPPPATH=[str(root / "scripts/simulator/include")])


def offline_transport(build_env, node):
    source = root / "scripts/simulator/SerialTransport.cpp"
    target = Path(build_env.subst("$BUILD_DIR")) / "simulator_adapter/SerialTransport.cpp"
    target.parent.mkdir(parents=True, exist_ok=True)
    data = source.read_bytes()
    if not target.exists() or target.read_bytes() != data:
        target.write_bytes(data)
    return build_env.File(str(target))


defines = env.ParseFlags(env.GetProjectOption("build_flags", []))["CPPDEFINES"]
if any((d[0] if isinstance(d, (list, tuple)) else d) == "CROSSPOINT_SERIAL_READER" for d in defines):
    env.AddBuildMiddleware(offline_transport, "*src/serial/SerialTransport.cpp")
