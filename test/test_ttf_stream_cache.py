"""Exercise the production streamed-TTF cache with an instrumented in-memory HAL."""

import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'src/SdCardFontSystem.cpp').read_text()
header = (ROOT / 'src/SdCardFontSystem.h').read_text()


def function(signature):
    start = source.index(signature)
    return source[start:source.index('\n}\n', start) + 3]


helpers = source[source.index('uint16_t readBe16('):source.index('#endif  // CROSSPOINT_VECTOR_FONTS')]
start = header.index('  struct TtfSource {')
source_struct = header[start:header.index('\n  };', start) + 5]
harness = r'''
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>
#define LOG_ERR(...) ((void)0)
#define LOG_DBG(...) ((void)0)
#define MALLOC_CAP_SPIRAM 1
static size_t largestBlock = 8 * 1024 * 1024;
size_t heap_caps_get_largest_free_block(int) { return largestBlock; }
struct HalMemory {
  using PsramBuffer = std::unique_ptr<uint8_t[]>;
  static inline bool fail = false;
  static inline size_t requested = 0;
  static PsramBuffer allocatePsram(size_t n) {
    requested = n;
    return fail ? nullptr : std::make_unique<uint8_t[]>(n);
  }
};
struct HalFile {
  static inline std::vector<uint8_t> data;
  static inline unsigned reads = 0;
  static inline size_t shortAt = SIZE_MAX;
  size_t pos = 0;
  bool seek(size_t p) { pos = p; return p <= data.size(); }
  int read(void* out, size_t n) {
    ++reads;
    if (pos > data.size()) return 0;
    n = std::min(n, data.size() - pos);
    if (pos == shortAt && n) --n;
    if (n) memcpy(out, data.data() + pos, n);
    pos += n;
    return n;
  }
  size_t size() const { return data.size(); }
  explicit operator bool() const { return true; }
  void close() {}
};
struct StorageMock { HalFile open(const char*) { return {}; } } Storage;
struct SdCardFontRegistry {
  static unsigned long halFileRead(void* ctx, unsigned long at, unsigned char* out, unsigned long n) {
    auto& f = *static_cast<HalFile*>(ctx);
    return f.seek(at) ? f.read(out, n) : 0;
  }
};
'''
harness += helpers + '\nclass SdCardFontSystem { public:\n' + source_struct + r'''
  static bool openTtfSource(TtfSource&, const std::string&);
  static unsigned long prefixRead(void*, unsigned long, unsigned char*, unsigned long);
};
'''
harness += function('bool SdCardFontSystem::openTtfSource(')
harness += function('unsigned long SdCardFontSystem::prefixRead(')
harness += r'''
void put32(size_t at, uint32_t n) {
  for (int i=0;i<4;++i) HalFile::data[at+i] = n >> (24-8*i);
}
void record(int index, const char* tag, uint32_t at, uint32_t n) {
  const size_t p = 12 + index*16;
  memcpy(HalFile::data.data()+p, tag, 4);
  put32(p+8, at); put32(p+12, n);
}
void fixture() {
  HalFile::data.resize(1024);
  for (size_t i=0;i<1024;++i) HalFile::data[i] = i*13;
  put32(0, 0x00010000); HalFile::data[4]=0; HalFile::data[5]=2;
  record(0,"cmap",64,64); record(1,"HVAR",768,64);
  HalFile::reads=0; HalFile::shortAt=SIZE_MAX;
  HalMemory::fail=false; largestBlock=8*1024*1024;
}
int main() {
  fixture(); HalFile file;
  auto p = computeTtfCachePlan(file,1024,256);
  assert(p.prefixBytes==128 && p.hvarOffset==768 && p.hvarBytes==64);
  assert(computeTtfCachePlan(file,1024,160).hvarBytes==0);
  assert(computeTtfCachePlan(file,1024,192).hvarBytes==64);
  assert(computeTtfCachePlan(file,1024,16).prefixBytes==16);
  for (size_t budget=0; budget<=2048; ++budget) {
    const auto bounded=computeTtfCachePlan(file,1024,budget);
    assert(bounded.prefixBytes+bounded.hvarBytes<=budget);
    assert(bounded.prefixBytes<=1024);
  }
  record(1,"HVAR",100,16); // already in prefix
  assert(computeTtfCachePlan(file,1024,256).hvarBytes==0);
  record(1,"HVAR",1020,64); // invalid table extent
  assert(computeTtfCachePlan(file,1024,256).hvarBytes==0);
  record(1,"HVAR",UINT32_MAX,UINT32_MAX);
  assert(computeTtfCachePlan(file,1024,256).hvarBytes==0);
  record(1,"glyf",768,64); // static font
  assert(computeTtfCachePlan(file,1024,256).hvarBytes==0);
  put32(0,0x74746366); // TTC: bounded prefix fallback
  p = computeTtfCachePlan(file,1024,256);
  assert(p.prefixBytes==256 && p.hvarBytes==0);
  fixture(); HalFile::shortAt=0;
  assert(computeTtfCachePlan(file,1024,256).prefixBytes==256);
  fixture(); HalFile::shortAt=12;
  assert(computeTtfCachePlan(file,1024,256).prefixBytes==256);

  fixture(); SdCardFontSystem::TtfSource s;
  assert(SdCardFontSystem::openTtfSource(s,"font"));
  assert(s.prefixBytes==128 && s.hvarBytes==64 && HalMemory::requested==192);
  uint8_t out[128]{};
  const auto check = [&](unsigned long at, unsigned long n, unsigned extraReads) {
    const auto before=HalFile::reads;
    assert(SdCardFontSystem::prefixRead(&s,at,out,n)==n);
    assert(HalFile::reads==before+extraReads);
    assert(!n || memcmp(out,HalFile::data.data()+at,n)==0);
  };
  check(64,8,0); check(768,64,0); check(790,12,0);
  check(120,16,1); // prefix boundary splits
  check(760,16,1); check(824,16,1); // HVAR boundary streams
  check(832,8,1); check(127,0,0); check(768,0,0);
  assert(SdCardFontSystem::prefixRead(&s,768,nullptr,0)==0);
  assert(SdCardFontSystem::prefixRead(&s,1024,out,1)==0);
  std::atomic<bool> failed{false}; s.uiReadFailed=&failed;
  HalFile::shortAt=900;
  assert(SdCardFontSystem::prefixRead(&s,900,out,8)==7 && failed.load());
  failed=false; HalFile::shortAt=SIZE_MAX;
  assert(SdCardFontSystem::prefixRead(&s,1024,out,8)==0 && !failed.load());

  for (int mode=0;mode<4;++mode) {
    fixture(); SdCardFontSystem::TtfSource fallback;
    if (mode==0) HalMemory::fail=true;
    if (mode==1) largestBlock=0;
    if (mode==2) HalFile::shortAt=768;
    if (mode==3) HalFile::shortAt=0;
    assert(SdCardFontSystem::openTtfSource(fallback,"font"));
    assert(!fallback.bytes && !fallback.prefixBytes && !fallback.hvarBytes);
    HalFile::shortAt=SIZE_MAX;
    assert(SdCardFontSystem::prefixRead(&fallback,768,out,8)==8);
    assert(memcmp(out,HalFile::data.data()+768,8)==0);
  }
}
'''
with tempfile.TemporaryDirectory(prefix='ttf-stream-cache-') as directory:
    cpp = Path(directory) / 'cache.cpp'
    exe = Path(directory) / 'cache'
    cpp.write_text(harness)
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++20', '-Wall', '-Wextra', '-Werror',
                    *shlex.split(os.environ.get('CXXFLAGS', '')), '-UNDEBUG', str(cpp), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('TTF stream cache: planning, ranges, I/O failure and allocation fallback passed')
