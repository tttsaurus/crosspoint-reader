#include "SerialStore.h"

#if defined(CROSSPOINT_SERIAL_READER)
#include <ArduinoJson.h>
#include <HalMemory.h>
#include <Logging.h>
#include <expat.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <iterator>
#include <utility>

#include "SerialPolicy.h"

namespace SerialReader {
namespace {
constexpr char ROOT[] = "/.crosspoint/serial";
constexpr char MODULE[] = "SER";
constexpr size_t HEADER_BYTES = 20;
constexpr uint8_t MAGIC[4] = {'S', 'R', 'C', '1'};
constexpr uint32_t MAX_ARTIFACT_BYTES = 512 * 1024;
constexpr uint32_t MAX_ARCHIVE_UNCOMPRESSED = 768 * 1024;
constexpr char HEX_DIGITS[] = "0123456789abcdef";
constexpr uint8_t INDEX_MAGIC[4] = {'S', 'I', 'D', 'X'};

void put32(uint8_t* p, const uint32_t value) {
  p[0] = value;
  p[1] = value >> 8;
  p[2] = value >> 16;
  p[3] = value >> 24;
}
uint32_t get32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
         static_cast<uint32_t>(p[3]) << 24;
}
uint32_t crc32(const uint8_t* data, const size_t length) {
  uint32_t crc = 0xffffffffU;
  for (size_t i = 0; i < length; ++i) {
    crc ^= data[i];
    for (uint8_t bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
  }
  return ~crc;
}
uint32_t updateCrc32(uint32_t crc, const uint8_t* data, const size_t length) {
  for (size_t i = 0; i < length; ++i) {
    crc ^= data[i];
    for (uint8_t bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
  }
  return crc;
}

bool writeExact(HalFile& file, const uint8_t* bytes, const size_t length) {
  return file.write(bytes, length) == length;
}

bool decodeHex(const char* text, uint8_t* bytes, const size_t byteCount) {
  if (!text || std::strlen(text) != byteCount * 2) return false;
  for (size_t i = 0; i < byteCount; ++i) {
    auto nibble = [](char c) -> int {
      if (c >= '0' && c <= '9') return c - '0';
      if (c >= 'a' && c <= 'f') return c - 'a' + 10;
      return -1;
    };
    const int hi = nibble(text[i * 2]);
    const int lo = nibble(text[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return true;
}

template <typename Entry>
bool matchesOwner(const Entry& entry, const uint8_t* digest, const uint8_t* bookKey) {
  return std::memcmp(entry.digest, digest, 32) == 0 && std::memcmp(entry.bookKey, bookKey, 32) == 0;
}

uint16_t readLe16(const uint8_t* b) { return static_cast<uint16_t>(b[0] | (static_cast<uint16_t>(b[1]) << 8)); }
uint32_t readLe32(const uint8_t* b) {
  return static_cast<uint32_t>(b[0]) | static_cast<uint32_t>(b[1]) << 8 | static_cast<uint32_t>(b[2]) << 16 |
         static_cast<uint32_t>(b[3]) << 24;
}

bool safeZipPath(const char* path, const size_t length) {
  if (length == 0 || path[0] == '/' || path[0] == '\\' || std::memchr(path, '\\', length)) return false;
  for (size_t i = 0; i + 1 < length; ++i)
    if (path[i] == '.' && path[i + 1] == '.') return false;
  return true;
}

struct MarkupState {
  XML_Parser parser = nullptr;
  unsigned depth = 0, spines = 0, spineItems = 0;
  bool invalid = false;
  void reject() {
    invalid = true;
    XML_StopParser(parser, XML_FALSE);
  }
};

void startMarkup(void* context, const char* name, const char** attributes) {
  auto& state = *static_cast<MarkupState*>(context);
  static constexpr const char* TAGS[] = {"container", "rootfiles",
                                         "rootfile",  "package",
                                         "metadata",  "dc:identifier",
                                         "dc:title",  "dc:description",
                                         "meta",      "manifest",
                                         "item",      "spine",
                                         "itemref",   "html",
                                         "head",      "title",
                                         "body",      "nav",
                                         "ol",        "li",
                                         "a",         "p"};
  if (++state.depth > 32 || std::none_of(std::begin(TAGS), std::end(TAGS),
                                         [name](const char* allowed) { return std::strcmp(name, allowed) == 0; })) {
    state.reject();
    return;
  }
  if (!std::strcmp(name, "spine")) ++state.spines;
  if (!std::strcmp(name, "itemref")) ++state.spineItems;
  static constexpr const char* ATTRIBUTES[] = {"version",    "unique-identifier", "id",    "property",
                                               "media-type", "properties",        "idref", "epub:type"};
  unsigned count = 0;
  for (const char** attribute = attributes; *attribute; attribute += 2) {
    const char* key = attribute[0];
    const char* value = attribute[1];
    bool allowed = std::strlen(value) <= 256 && ++count <= 16;
    if (!std::strcmp(key, "xmlns")) {
      allowed &= !std::strcmp(value, "urn:oasis:names:tc:opendocument:xmlns:container") ||
                 !std::strcmp(value, "http://www.idpf.org/2007/opf") ||
                 !std::strcmp(value, "http://www.w3.org/1999/xhtml");
    } else if (!std::strcmp(key, "xmlns:dc"))
      allowed &= !std::strcmp(value, "http://purl.org/dc/elements/1.1/");
    else if (!std::strcmp(key, "xmlns:epub"))
      allowed &= !std::strcmp(value, "http://www.idpf.org/2007/ops");
    else if (!std::strcmp(key, "href"))
      allowed &= !std::strcmp(value, "nav.xhtml") || !std::strcmp(value, "chapter.xhtml");
    else if (!std::strcmp(key, "full-path"))
      allowed &= !std::strcmp(value, "OEBPS/content.opf");
    else
      allowed &= std::any_of(std::begin(ATTRIBUTES), std::end(ATTRIBUTES),
                             [key](const char* candidate) { return !std::strcmp(key, candidate); });
    if (!allowed) {
      state.reject();
      return;
    }
  }
}

bool validateMarkup(HalFile& file, const uint32_t offset, const uint32_t length, const uint32_t expectedCrc,
                    const bool requireSpine) {
  if (!length) return false;
  MarkupState state;
  state.parser = XML_ParserCreate("UTF-8");
  if (!state.parser) return false;
  XML_SetUserData(state.parser, &state);
  XML_SetElementHandler(state.parser, startMarkup,
                        [](void* context, const char*) { --static_cast<MarkupState*>(context)->depth; });
  XML_SetStartDoctypeDeclHandler(state.parser, [](void* context, const char*, const char*, const char*, int) {
    static_cast<MarkupState*>(context)->reject();
  });
  std::array<uint8_t, 128> buffer{};
  uint32_t crc = 0xffffffffU, remaining = length;
  bool valid = file.seek64(offset);
  bool inTag = false;
  char quote = 0, previous = 0;
  unsigned tagBytes = 0, entityBytes = 0;
  while (valid && remaining) {
    const size_t want = std::min<size_t>(remaining, buffer.size());
    const int got = file.read(buffer.data(), want);
    valid = got == static_cast<int>(want);
    if (!valid) break;
    // Bound Expat's unfinished-token storage before passing it another chunk.
    for (size_t i = 0; valid && i < want; ++i) {
      const char c = static_cast<char>(buffer[i]);
      if (previous == '<' && c == '!') valid = false;
      if (entityBytes && (++entityBytes > 32 || c == ';')) {
        if (entityBytes > 32) valid = false;
        entityBytes = 0;
      } else if (c == '&')
        entityBytes = 1;
      if (inTag) {
        if (++tagBytes > 1024) valid = false;
        if (quote) {
          if (c == quote) quote = 0;
        } else if (c == '\'' || c == '"')
          quote = c;
        else if (c == '>')
          inTag = false;
      } else if (c == '<') {
        inTag = true;
        tagBytes = 1;
      }
      previous = c;
    }
    if (!valid) break;
    crc = updateCrc32(crc, buffer.data(), want);
    remaining -= want;
    valid =
        XML_Parse(state.parser, reinterpret_cast<const char*>(buffer.data()), want, remaining == 0) == XML_STATUS_OK;
  }
  XML_ParserFree(state.parser);
  return valid && !remaining && !state.invalid && ~crc == expectedCrc &&
         (!requireSpine || (state.spines == 1 && state.spineItems == 1));
}

bool validateEpub(HalFile& file, const uint32_t fileBytes) {
  // Artifact v1 is the host packager's five stored members, without ZIP comments.
  uint8_t end[22];
  if (fileBytes < sizeof(end) || !file.seek64(fileBytes - sizeof(end)) || file.read(end, sizeof(end)) != sizeof(end) ||
      readLe32(end) != 0x06054b50 || readLe16(end + 4) || readLe16(end + 6) || readLe16(end + 8) != 5 ||
      readLe16(end + 10) != 5 || readLe16(end + 20))
    return false;
  const uint32_t centralBytes = readLe32(end + 12), centralOffset = readLe32(end + 16);
  if (static_cast<uint64_t>(centralOffset) + centralBytes != fileBytes - sizeof(end) || !file.seek64(centralOffset))
    return false;
  uint32_t totalUncompressed = 0;
  uint8_t memberMask = 0;
  static constexpr const char* ALLOWED[] = {"mimetype", "META-INF/container.xml", "OEBPS/content.opf",
                                            "OEBPS/nav.xhtml", "OEBPS/chapter.xhtml"};
  for (uint16_t i = 0; i < 5; ++i) {
    uint8_t header[46];
    if (file.read(header, sizeof(header)) != sizeof(header) || readLe32(header) != 0x02014b50) return false;
    const uint32_t expectedCrc = readLe32(header + 16), compressed = readLe32(header + 20),
                   uncompressed = readLe32(header + 24), localOffset = readLe32(header + 42);
    const uint16_t nameLen = readLe16(header + 28);
    if (!nameLen || nameLen >= 32 || readLe16(header + 8) || readLe16(header + 10) || readLe16(header + 30) ||
        readLe16(header + 32) || readLe16(header + 34) || compressed != uncompressed ||
        ((readLe32(header + 38) >> 16) & 0170000) == 0120000 ||
        uncompressed > MAX_ARCHIVE_UNCOMPRESSED - totalUncompressed)
      return false;
    char name[32];
    if (file.read(name, nameLen) != nameLen || !safeZipPath(name, nameLen)) return false;
    name[nameLen] = 0;
    int member = -1;
    for (size_t candidate = 0; candidate < std::size(ALLOWED); ++candidate)
      if (!std::strcmp(name, ALLOWED[candidate])) member = candidate;
    if (member < 0 || (memberMask & (1U << member))) return false;
    memberMask |= static_cast<uint8_t>(1U << member);
    totalUncompressed += uncompressed;
    const uint32_t position = file.position();
    uint8_t local[30];
    if (!file.seek64(localOffset) || file.read(local, sizeof(local)) != sizeof(local) ||
        readLe32(local) != 0x04034b50 || readLe16(local + 6) || readLe16(local + 8) ||
        readLe32(local + 14) != expectedCrc || readLe32(local + 18) != compressed ||
        readLe32(local + 22) != uncompressed || readLe16(local + 26) != nameLen || readLe16(local + 28))
      return false;
    char localName[32];
    if (file.read(localName, nameLen) != nameLen || std::memcmp(localName, name, nameLen)) return false;
    const uint32_t dataOffset = file.position();
    if (static_cast<uint64_t>(dataOffset) + uncompressed > centralOffset) return false;
    if (member == 0) {
      char mime[20];
      if (i != 0 || localOffset != 0 || uncompressed != sizeof(mime) || file.read(mime, sizeof(mime)) != sizeof(mime) ||
          std::memcmp(mime, "application/epub+zip", sizeof(mime)) ||
          crc32(reinterpret_cast<const uint8_t*>(mime), sizeof(mime)) != expectedCrc)
        return false;
    } else if (!validateMarkup(file, dataOffset, uncompressed, expectedCrc, member == 2))
      return false;
    if (!file.seek64(position)) return false;
  }
  return memberMask == 0x1f && file.position() == centralOffset + centralBytes;
}

bool removeTree(const std::string& path, uint8_t depth, uint16_t& visited) {
  if (depth > 8 || visited >= 1024) return false;
  HalFile directory = Storage.open(path.c_str());
  if (!directory || !directory.isDirectory()) return Storage.remove(path.c_str());
  for (HalFile item = directory.openNextFile(); item; item = directory.openNextFile()) {
    if (++visited > 1024) return false;
    char name[256]{};
    if (!item.getName(name, sizeof(name)) || !name[0]) return false;
    item.close();
    const std::string child = path + "/" + name;
    if (!removeTree(child, depth + 1, visited)) return false;
  }
  directory.close();
  return Storage.rmdir(path.c_str());
}

bool treeBytes(const std::string& path, uint8_t depth, uint16_t& visited, uint64_t& bytes) {
  if (depth > 8 || visited >= 1024) return false;
  HalFile directory = Storage.open(path.c_str());
  if (!directory) return true;
  if (!directory.isDirectory()) {
    bytes += directory.fileSize64();
    ++visited;
    return true;
  }
  for (HalFile item = directory.openNextFile(); item; item = directory.openNextFile()) {
    if (++visited > 1024) return false;
    char name[256]{};
    if (!item.getName(name, sizeof(name)) || !name[0]) return false;
    const bool isDir = item.isDirectory();
    const uint64_t size = isDir ? 0 : item.fileSize64();
    item.close();
    if (isDir) {
      if (!treeBytes(path + "/" + name, depth + 1, visited, bytes)) return false;
    } else {
      bytes += size;
    }
  }
  return true;
}

bool validateRecord(const std::string& path, uint32_t& generation, uint32_t& payloadLength, uint32_t& checksum) {
  HalFile file;
  if (!Storage.openFileForRead(MODULE, path, file) || file.fileSize64() < HEADER_BYTES) return false;
  uint8_t header[HEADER_BYTES];
  if (file.read(header, sizeof(header)) != sizeof(header) || std::memcmp(header, MAGIC, sizeof(MAGIC)) != 0)
    return false;
  if (get32(header + 4) != STATE_SCHEMA) return false;
  generation = get32(header + 8);
  payloadLength = get32(header + 12);
  checksum = get32(header + 16);
  if (file.fileSize64() != HEADER_BYTES + payloadLength) return false;
  if (payloadLength > METADATA_MAX_BYTES) return false;
  uint32_t crc = 0xffffffffU;
  uint32_t remaining = payloadLength;
  std::array<uint8_t, 128> buffer{};
  while (remaining) {
    const size_t amount = std::min<size_t>(remaining, buffer.size());
    if (file.read(buffer.data(), amount) != static_cast<int>(amount)) return false;
    crc = updateCrc32(crc, buffer.data(), amount);
    remaining -= amount;
  }
  return ~crc == checksum;
}

}  // namespace

bool isOpaqueId(const char* value) {
  if (!value || !*value) return false;
  const size_t length = std::strlen(value);
  if (length > ID_MAX_BYTES) return false;
  for (size_t i = 0; i < length; ++i) {
    const auto c = static_cast<uint8_t>(value[i]);
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
          c == ':' || c == '-'))
      return false;
  }
  return true;
}

bool isDigest(const char* value) {
  if (!value || std::strlen(value) != DIGEST_HEX_BYTES) return false;
  for (size_t i = 0; i < DIGEST_HEX_BYTES; ++i) {
    const char c = value[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

SerialStore::SerialStore(CacheLimits limits)
    : _limits(limits),
      _indexBuffer(HalMemory::allocatePsram(INDEX_CAPACITY)),
      _stateBuffer(HalMemory::allocatePsram(STATE_MAX_BYTES)) {}

std::string SerialStore::stateBasePath(const RecordKind kind, const char* key) const {
  switch (kind) {
    case RecordKind::Config:
      return std::string(ROOT) + "/config";
    case RecordKind::Shelf:
      return std::string(ROOT) + "/shelf/state";
    case RecordKind::Progress:
      return std::string(ROOT) + "/books/" + (key ? key : "") + "/progress";
    case RecordKind::Metadata:
      return std::string(ROOT) + "/books/" + (key ? key : "") + "/metadata";
  }
  return {};
}

std::string SerialStore::objectPath(const char* digest) const {
  if (!isDigest(digest)) return {};
  return std::string(ROOT) + "/objects/" + std::string(digest, 2) + "/" + digest + ".epub";
}

std::string SerialStore::artifactPath(const char* digest) {
  if (!isDigest(digest)) return {};
  return std::string(ROOT) + "/objects/" + std::string(digest, 2) + "/" + digest + ".epub";
}

std::string SerialStore::derivedCacheRoot(const char* digest) {
  if (!isDigest(digest)) return {};
  return std::string(ROOT) + "/layouts/" + digest;
}

std::string SerialStore::bookKeyForId(const char* bookId) {
  if (!isOpaqueId(bookId)) return {};
  uint8_t hash[32];
  mbedtls_sha256_context context;
  mbedtls_sha256_init(&context);
  mbedtls_sha256_starts(&context, 0);
  mbedtls_sha256_update(&context, reinterpret_cast<const uint8_t*>(bookId), std::strlen(bookId));
  mbedtls_sha256_finish(&context, hash);
  mbedtls_sha256_free(&context);
  std::string result(64, '0');
  for (size_t i = 0; i < sizeof(hash); ++i) {
    result[i * 2] = HEX_DIGITS[hash[i] >> 4];
    result[i * 2 + 1] = HEX_DIGITS[hash[i] & 15];
  }
  return result;
}

StoreResult SerialStore::recover() {
  if (!Storage.ensureDirectoryExists(ROOT) || !Storage.ensureDirectoryExists((std::string(ROOT) + "/shelf").c_str()) ||
      !Storage.ensureDirectoryExists((std::string(ROOT) + "/books").c_str()) ||
      !Storage.ensureDirectoryExists((std::string(ROOT) + "/objects").c_str()) ||
      !Storage.ensureDirectoryExists((std::string(ROOT) + "/staging").c_str()) ||
      !Storage.ensureDirectoryExists((std::string(ROOT) + "/layouts").c_str()) ||
      !Storage.ensureDirectoryExists((std::string(ROOT) + "/index").c_str()))
    return StoreResult::IoError;
  if (!_indexBuffer || !_stateBuffer) return StoreResult::ResourceLow;
  size_t indexLength = 0;
  auto result = loadIndex(_indexBuffer.get(), INDEX_CAPACITY, indexLength);
  if (result == StoreResult::NotFound) {
    auto* header = reinterpret_cast<IndexHeader*>(_indexBuffer.get());
    std::memset(header, 0, sizeof(*header));
    std::memcpy(header->magic, INDEX_MAGIC, sizeof(INDEX_MAGIC));
    header->version = 1;
    result = saveIndex(reinterpret_cast<uint8_t*>(header), sizeof(*header));
  }
  if (result != StoreResult::Ok) return result;
  auto* header = reinterpret_cast<IndexHeader*>(_indexBuffer.get());
  auto* entries = reinterpret_cast<IndexEntry*>(_indexBuffer.get() + sizeof(IndexHeader));
  bool changed = false;
  for (uint16_t i = 0; i < header->count;) {
    char digest[65];
    for (size_t b = 0; b < 32; ++b) {
      digest[b * 2] = HEX_DIGITS[entries[i].digest[b] >> 4];
      digest[b * 2 + 1] = HEX_DIGITS[entries[i].digest[b] & 15];
    }
    digest[64] = 0;
    const std::string path = objectPath(digest);
    HalFile object;
    if (!Storage.openFileForRead(MODULE, path, object) || object.fileSize64() != entries[i].objectBytes) {
      std::memmove(entries + i, entries + i + 1, (header->count - i - 1) * sizeof(IndexEntry));
      --header->count;
      changed = true;
      continue;
    }
    uint16_t layoutVisited = 0;
    uint64_t layoutBytes = 0;
    if (!treeBytes(derivedCacheRoot(digest), 0, layoutVisited, layoutBytes) || layoutBytes > UINT32_MAX)
      return StoreResult::Corrupt;
    if (entries[i].layoutBytes != layoutBytes) {
      entries[i].layoutBytes = static_cast<uint32_t>(layoutBytes);
      changed = true;
    }
    ++i;
  }
  if (changed) {
    indexLength = sizeof(IndexHeader) + header->count * sizeof(IndexEntry);
    result = saveIndex(_indexBuffer.get(), indexLength);
    if (result != StoreResult::Ok) return result;
  }
  // Remove unreferenced object files left by power loss between publication and index commit.
  HalFile root = Storage.open((std::string(ROOT) + "/objects").c_str());
  if (!root || !root.isDirectory()) return StoreResult::IoError;
  uint16_t visited = 0;
  for (HalFile prefix = root.openNextFile(); prefix; prefix = root.openNextFile()) {
    if (++visited > 1024) return StoreResult::Corrupt;
    if (!prefix.isDirectory()) continue;
    char prefixName[8]{};
    if (!prefix.getName(prefixName, sizeof(prefixName)) || std::strlen(prefixName) != 2) return StoreResult::Corrupt;
    for (HalFile object = prefix.openNextFile(); object; object = prefix.openNextFile()) {
      if (++visited > 1024) return StoreResult::Corrupt;
      char name[80]{};
      if (!object.getName(name, sizeof(name))) return StoreResult::Corrupt;
      object.close();
      const size_t n = std::strlen(name);
      if (n != 69 || std::strcmp(name + 64, ".epub") != 0) return StoreResult::Corrupt;
      name[64] = 0;
      if (!isDigest(name)) return StoreResult::Corrupt;
      bool referenced = false;
      for (uint16_t i = 0; i < header->count; ++i) {
        char indexed[65];
        for (size_t b = 0; b < 32; ++b) {
          indexed[b * 2] = HEX_DIGITS[entries[i].digest[b] >> 4];
          indexed[b * 2 + 1] = HEX_DIGITS[entries[i].digest[b] & 15];
        }
        indexed[64] = 0;
        if (std::strcmp(indexed, name) == 0) referenced = true;
      }
      if (name[0] != prefixName[0] || name[1] != prefixName[1]) return StoreResult::Corrupt;
      if (!referenced && !Storage.remove((std::string(ROOT) + "/objects/" + prefixName + "/" + name + ".epub").c_str()))
        return StoreResult::IoError;
    }
    prefix.close();
  }
  root.close();
  HalFile layouts = Storage.open((std::string(ROOT) + "/layouts").c_str());
  if (!layouts || !layouts.isDirectory()) return StoreResult::IoError;
  for (HalFile layout = layouts.openNextFile(); layout; layout = layouts.openNextFile()) {
    if (++visited > 1024) return StoreResult::Corrupt;
    char name[80]{};
    if (!layout.isDirectory() || !layout.getName(name, sizeof(name)) || !isDigest(name)) return StoreResult::Corrupt;
    layout.close();
    uint8_t raw[32];
    decodeHex(name, raw, 32);
    const bool referenced = std::any_of(entries, entries + header->count,
                                        [&](const IndexEntry& entry) { return !std::memcmp(entry.digest, raw, 32); });
    uint16_t removed = 0;
    if (!referenced && !removeTree(derivedCacheRoot(name), 0, removed)) return StoreResult::IoError;
  }
  layouts.close();
  const auto clearTemps = [](const std::string& base) {
    for (const char* suffix : {".0.tmp", ".1.tmp"}) {
      const std::string path = base + suffix;
      if (Storage.exists(path.c_str()) && !Storage.remove(path.c_str())) return false;
    }
    return true;
  };
  if (!clearTemps(std::string(ROOT) + "/config") || !clearTemps(std::string(ROOT) + "/shelf/state"))
    return StoreResult::IoError;
  HalFile books = Storage.open((std::string(ROOT) + "/books").c_str());
  uint16_t bookCount = 0;
  for (HalFile book = books.openNextFile(); book; book = books.openNextFile()) {
    if (++bookCount > _limits.maxShelfEntries) return StoreResult::QuotaExceeded;
    char key[80]{};
    if (!book.isDirectory() || !book.getName(key, sizeof(key)) || !isDigest(key)) return StoreResult::Corrupt;
    book.close();
    const std::string base = std::string(ROOT) + "/books/" + key;
    if (!clearTemps(base + "/progress") || !clearTemps(base + "/metadata")) return StoreResult::IoError;
  }
  books.close();
  abortArtifact();
  return evictToBudget(0);
}

StoreResult SerialStore::loadIndex(uint8_t* bytes, const size_t capacity, size_t& length) const {
  const std::string base = std::string(ROOT) + "/index/cache";
  const auto result = readRecord(base, bytes, capacity, length);
  if (result != StoreResult::Ok) return result;
  if (length < sizeof(IndexHeader)) return StoreResult::Corrupt;
  const auto* header = reinterpret_cast<const IndexHeader*>(bytes);
  if (std::memcmp(header->magic, INDEX_MAGIC, sizeof(INDEX_MAGIC)) != 0 || header->version != 1 ||
      header->count > MAX_INDEX_ENTRIES || length != sizeof(IndexHeader) + header->count * sizeof(IndexEntry))
    return StoreResult::Corrupt;
  return StoreResult::Ok;
}

StoreResult SerialStore::saveIndex(const uint8_t* bytes, const size_t length) {
  return writeRecord(std::string(ROOT) + "/index/cache", bytes, length, METADATA_MAX_BYTES);
}

StoreResult SerialStore::readRecord(const std::string& basePath, uint8_t* out, const size_t capacity,
                                    size_t& length) const {
  uint32_t gen[2]{}, len[2]{}, crc[2]{};
  const std::string paths[2] = {basePath + ".0", basePath + ".1"};
  const bool valid[2] = {validateRecord(paths[0], gen[0], len[0], crc[0]),
                         validateRecord(paths[1], gen[1], len[1], crc[1])};
  if (!valid[0] && !valid[1])
    return (Storage.exists(paths[0].c_str()) || Storage.exists(paths[1].c_str())) ? StoreResult::Corrupt
                                                                                  : StoreResult::NotFound;
  const size_t slot = !valid[0] || (valid[1] && gen[1] > gen[0]) ? 1 : 0;
  if (len[slot] > capacity) return StoreResult::TooLarge;
  HalFile file;
  uint8_t header[HEADER_BYTES];
  if (!Storage.openFileForRead(MODULE, paths[slot], file) || file.read(header, HEADER_BYTES) != HEADER_BYTES ||
      file.read(out, len[slot]) != static_cast<int>(len[slot]))
    return StoreResult::IoError;
  length = len[slot];
  return StoreResult::Ok;
}

StoreResult SerialStore::writeRecord(const std::string& basePath, const uint8_t* bytes, const size_t length,
                                     const size_t cap) {
  if ((!bytes && length) || length > cap || length > METADATA_MAX_BYTES) return StoreResult::TooLarge;
  if (basePath.rfind(std::string(ROOT) + "/index/", 0) != 0) {
    uint64_t protectedBytes = 0;
    const auto budget = protectedStateUsage(protectedBytes);
    if (budget != StoreResult::Ok) return budget;
    if (protectedBytes + HEADER_BYTES + length > _limits.protectedStateBytes) return StoreResult::QuotaExceeded;
  }
  size_t currentLength = 0;
  uint8_t currentHeader[HEADER_BYTES];
  uint32_t generations[2]{}, sizes[2]{}, checksums[2]{};
  const std::string paths[2] = {basePath + ".0", basePath + ".1"};
  const bool valid[2] = {validateRecord(paths[0], generations[0], sizes[0], checksums[0]),
                         validateRecord(paths[1], generations[1], sizes[1], checksums[1])};
  const uint32_t nextGeneration = (valid[0] && generations[0] > generations[1] ? generations[0]
                                   : valid[1]                                  ? generations[1]
                                                                               : 0) +
                                  1;
  const size_t slot = nextGeneration & 1U;
  uint8_t header[HEADER_BYTES]{};
  std::memcpy(header, MAGIC, sizeof(MAGIC));
  put32(header + 4, STATE_SCHEMA);
  put32(header + 8, nextGeneration);
  put32(header + 12, static_cast<uint32_t>(length));
  put32(header + 16, crc32(bytes, length));
  const std::string tmp = paths[slot] + ".tmp";
  const size_t slash = basePath.find_last_of('/');
  if (slash == std::string::npos || !Storage.ensureDirectoryExists(basePath.substr(0, slash).c_str()))
    return StoreResult::IoError;
  {
    HalFile file;
    if (!Storage.openFileForWrite(MODULE, tmp, file) || !writeExact(file, header, sizeof(header)) ||
        !writeExact(file, bytes, length))
      return StoreResult::IoError;
    file.flush();
    if (!file.close()) return StoreResult::IoError;
  }
  // Validate the closed staging record before replacing this generation.
  uint32_t checkedGeneration = 0, checkedLength = 0, checkedCrc = 0;
  if (!validateRecord(tmp, checkedGeneration, checkedLength, checkedCrc) || checkedGeneration != nextGeneration)
    return StoreResult::Corrupt;
  if (!Storage.replaceFile(tmp.c_str(), paths[slot].c_str())) return StoreResult::IoError;
  (void)currentLength;
  (void)currentHeader;
  return StoreResult::Ok;
}

StoreResult SerialStore::protectedStateUsage(uint64_t& bytes) const {
  bytes = 0;
  auto addFile = [&](const std::string& path) -> bool {
    if (!Storage.exists(path.c_str())) return true;
    HalFile file;
    if (!Storage.openFileForRead(MODULE, path, file)) return false;
    bytes += file.fileSize64();
    return bytes <= _limits.protectedStateBytes;
  };
  for (const char* base : {"/config", "/shelf/state"}) {
    const std::string path = std::string(ROOT) + base;
    for (const char* slot : {".0", ".1", ".0.tmp", ".1.tmp"})
      if (!addFile(path + slot)) return StoreResult::QuotaExceeded;
  }
  HalFile books = Storage.open((std::string(ROOT) + "/books").c_str());
  if (!books || !books.isDirectory()) return StoreResult::IoError;
  uint16_t bookCount = 0;
  for (HalFile book = books.openNextFile(); book; book = books.openNextFile()) {
    if (++bookCount > _limits.maxShelfEntries) return StoreResult::QuotaExceeded;
    char key[80]{};
    if (!book.getName(key, sizeof(key)) || !isDigest(key)) return StoreResult::Corrupt;
    book.close();
    for (const char* record : {"/progress", "/metadata"}) {
      const std::string path = std::string(ROOT) + "/books/" + key + record;
      for (const char* slot : {".0", ".1", ".0.tmp", ".1.tmp"})
        if (!addFile(path + slot)) return StoreResult::QuotaExceeded;
    }
  }
  return StoreResult::Ok;
}

StoreResult SerialStore::readConfig(std::string& bytes) const {
  size_t length = 0;
  bytes.resize(STATE_MAX_BYTES);
  const auto result =
      readRecord(stateBasePath(RecordKind::Config), reinterpret_cast<uint8_t*>(bytes.data()), bytes.size(), length);
  if (result == StoreResult::Ok)
    bytes.resize(length);
  else
    bytes.clear();
  return result;
}
StoreResult SerialStore::writeConfig(const uint8_t* bytes, const size_t length) {
  return writeRecord(stateBasePath(RecordKind::Config), bytes, length, STATE_MAX_BYTES);
}
StoreResult SerialStore::readShelf(std::string& bytes) const {
  size_t length = 0;
  bytes.resize(SHELF_MAX_BYTES);
  const auto result =
      readRecord(stateBasePath(RecordKind::Shelf), reinterpret_cast<uint8_t*>(bytes.data()), bytes.size(), length);
  if (result == StoreResult::Ok)
    bytes.resize(length);
  else
    bytes.clear();
  return result;
}
StoreResult SerialStore::writeShelf(const uint8_t* bytes, const size_t length) {
  return writeRecord(stateBasePath(RecordKind::Shelf), bytes, length, SHELF_MAX_BYTES);
}

StoreResult SerialStore::readProgress(const char* bookKey, ProgressRecord& progress) const {
  if (!isDigest(bookKey)) return StoreResult::InvalidArgument;
  if (!_stateBuffer) return StoreResult::ResourceLow;
  uint8_t* buffer = _stateBuffer.get();
  size_t length = 0;
  const auto result = readRecord(stateBasePath(RecordKind::Progress, bookKey), buffer, STATE_MAX_BYTES, length);
  if (result != StoreResult::Ok) return result;
  JsonDocument doc;
  if (deserializeJson(doc, buffer, length)) return StoreResult::Corrupt;
  const char* book = doc["book_id"] | "";
  const char* chapter = doc["chapter_id"] | "";
  const char* revision = doc["content_revision"] | "";
  if (!isOpaqueId(book) || !isOpaqueId(chapter) || !isDigest(revision) || (doc["anchor_unit"] | 0) != 1)
    return StoreResult::Corrupt;
  progress.bookId = book;
  progress.chapterId = chapter;
  progress.contentRevision = revision;
  progress.anchorUnit = AnchorUnit::UnicodeScalar;
  progress.textOffset = doc["text_offset"] | 0U;
  progress.chapterFraction = doc["chapter_fraction"] | 0U;
  progress.layoutFingerprint = doc["layout_fingerprint"] | 0U;
  progress.pageHint = doc["page_hint"] | 0U;
  progress.sequence = doc["sequence"] | 0ULL;
  progress.updatedAt = doc["updated_at"] | 0ULL;
  if ((doc["schema"] | 0) != STATE_SCHEMA || progress.bookId.empty() ||
      bookKeyForId(progress.bookId.c_str()) != bookKey || progress.textOffset > 256 * 1024 ||
      progress.chapterFraction > 10000 || progress.pageHint > 60000 || progress.sequence > INT64_MAX)
    return StoreResult::Corrupt;
  return StoreResult::Ok;
}

StoreResult SerialStore::writeProgress(const char* bookKey, const ProgressRecord& progress) {
  if (!isDigest(bookKey) || !isOpaqueId(progress.bookId.c_str()) || !isOpaqueId(progress.chapterId.c_str()) ||
      !isDigest(progress.contentRevision.c_str()) || progress.anchorUnit != AnchorUnit::UnicodeScalar ||
      progress.schema != STATE_SCHEMA || bookKeyForId(progress.bookId.c_str()) != bookKey ||
      progress.textOffset > 256 * 1024 || progress.chapterFraction > 10000 || progress.pageHint > 60000 ||
      progress.sequence > INT64_MAX)
    return StoreResult::InvalidArgument;
  ProgressRecord existing;
  const auto current = readProgress(bookKey, existing);
  if (current != StoreResult::Ok && current != StoreResult::NotFound) return current;
  if (current == StoreResult::Ok && progress.sequence <= existing.sequence) return StoreResult::ProtectedData;
  JsonDocument doc;
  doc["schema"] = progress.schema;
  doc["book_id"] = progress.bookId;
  doc["chapter_id"] = progress.chapterId;
  doc["content_revision"] = progress.contentRevision;
  doc["anchor_unit"] = static_cast<uint8_t>(progress.anchorUnit);
  doc["text_offset"] = progress.textOffset;
  doc["chapter_fraction"] = progress.chapterFraction;
  doc["layout_fingerprint"] = progress.layoutFingerprint;
  doc["page_hint"] = progress.pageHint;
  doc["sequence"] = progress.sequence;
  doc["updated_at"] = progress.updatedAt;
  if (!_stateBuffer) return StoreResult::ResourceLow;
  uint8_t* buffer = _stateBuffer.get();
  const size_t length = serializeJson(doc, buffer, STATE_MAX_BYTES);
  if (length == 0 || length >= STATE_MAX_BYTES) return StoreResult::TooLarge;
  return writeRecord(stateBasePath(RecordKind::Progress, bookKey), buffer, length, STATE_MAX_BYTES);
}

StoreResult SerialStore::readMetadata(const char* bookKey, std::string& bytes) const {
  if (!isDigest(bookKey)) return StoreResult::InvalidArgument;
  size_t length = 0;
  bytes.resize(METADATA_MAX_BYTES);
  const auto result = readRecord(stateBasePath(RecordKind::Metadata, bookKey), reinterpret_cast<uint8_t*>(bytes.data()),
                                 bytes.size(), length);
  if (result == StoreResult::Ok)
    bytes.resize(length);
  else
    bytes.clear();
  return result;
}
StoreResult SerialStore::writeMetadata(const char* bookKey, const uint8_t* bytes, const size_t length) {
  if (!isDigest(bookKey)) return StoreResult::InvalidArgument;
  return writeRecord(stateBasePath(RecordKind::Metadata, bookKey), bytes, length, METADATA_MAX_BYTES);
}

StoreResult SerialStore::beginArtifact(const char* digest, const uint32_t expectedBytes) {
  return beginArtifact(digest, digest, expectedBytes, nullptr);
}

StoreResult SerialStore::beginArtifact(const char* bookKey, const char* digest, const uint32_t expectedBytes,
                                       const char* protectedDigest) {
  if (!isDigest(bookKey) || !isDigest(digest) || expectedBytes < 22 || expectedBytes > MAX_ARTIFACT_BYTES)
    return StoreResult::InvalidArgument;
  if (_stageOpen) return StoreResult::ProtectedData;
  if (!_indexBuffer || !_stateBuffer) return StoreResult::ResourceLow;
  const auto resources = HalMemory::getInternalHeap();
  const auto psram = HalMemory::getPsramHeap();
  const ResourceSnapshot snapshot{resources.freeBytes, resources.largestBlockBytes, psram.freeBytes,
                                  psram.largestBlockBytes};
  const auto decision = Policy::admit(snapshot, _admitted);
  _admitted = decision.allowRequested;
  if (!decision.allowRequested) return StoreResult::ResourceLow;
  const auto budget = evictToBudget(expectedBytes, protectedDigest, bookKey, digest);
  if (budget != StoreResult::Ok) return budget;
  uint64_t totalBytes = 0;
  if (!Storage.sdUsedBytes(totalBytes)) return StoreResult::IoError;
  const uint64_t capacity = Storage.sdTotalBytes();
  const uint64_t reserve = Policy::sdReserve(capacity, _limits);
  const uint64_t pending = _limits.globalBytes + _limits.protectedStateBytes + expectedBytes;
  if (totalBytes > capacity || pending > capacity - totalBytes || capacity - totalBytes - pending < reserve)
    return StoreResult::QuotaExceeded;
  abortArtifact();
  const std::string dir = std::string(ROOT) + "/objects/" + std::string(digest, 2);
  const std::string stage = std::string(ROOT) + "/staging/current.part";
  if (!Storage.ensureDirectoryExists(dir.c_str()) || !Storage.openFileForWrite(MODULE, stage, _staging))
    return StoreResult::IoError;
  mbedtls_sha256_init(&_hashContext);
  mbedtls_sha256_starts(&_hashContext, 0);
  _stageOpen = true;
  _stagedBytes = 0;
  std::memcpy(_pendingBookKey.data(), bookKey, 65);
  return StoreResult::Ok;
}

StoreResult SerialStore::writeArtifact(const uint8_t* bytes, const size_t length) {
  if (!_stageOpen || (!bytes && length) || length > MAX_ARTIFACT_BYTES - _stagedBytes)
    return StoreResult::InvalidArgument;
  if (_staging.write(bytes, length) != length) return StoreResult::IoError;
  mbedtls_sha256_update(&_hashContext, bytes, length);
  _stagedBytes += length;
  return StoreResult::Ok;
}

StoreResult SerialStore::commitArtifact(const char* digest, const uint32_t expectedBytes) {
  if (!_stageOpen || !isDigest(digest) || _stagedBytes != expectedBytes) return StoreResult::InvalidArgument;
  uint8_t actual[32];
  mbedtls_sha256_finish(&_hashContext, actual);
  mbedtls_sha256_free(&_hashContext);
  _staging.flush();
  _staging.close();
  _stageOpen = false;
  for (size_t i = 0; i < sizeof(actual); ++i) {
    if (digest[i * 2] != HEX_DIGITS[actual[i] >> 4] || digest[i * 2 + 1] != HEX_DIGITS[actual[i] & 15]) {
      Storage.remove((std::string(ROOT) + "/staging/current.part").c_str());
      return StoreResult::Corrupt;
    }
  }
  HalFile file;
  const std::string staging = std::string(ROOT) + "/staging/current.part";
  if (!Storage.openFileForRead(MODULE, staging, file) || file.fileSize64() != expectedBytes)
    return StoreResult::IoError;
  if (!validateEpub(file, expectedBytes)) return StoreResult::Corrupt;
  file.close();
  const std::string finalPath = objectPath(digest);
  if (Storage.exists(finalPath.c_str())) {
    Storage.remove(staging.c_str());
    HalFile existing;
    if (!Storage.openFileForRead(MODULE, finalPath, existing) || existing.fileSize64() != expectedBytes)
      return StoreResult::Corrupt;
    mbedtls_sha256_context verify;
    mbedtls_sha256_init(&verify);
    mbedtls_sha256_starts(&verify, 0);
    while (existing.available() > 0) {
      const int count = existing.read(_ioBuffer.data(), _ioBuffer.size());
      if (count <= 0) {
        mbedtls_sha256_free(&verify);
        return StoreResult::IoError;
      }
      mbedtls_sha256_update(&verify, _ioBuffer.data(), count);
    }
    uint8_t verified[32];
    mbedtls_sha256_finish(&verify, verified);
    mbedtls_sha256_free(&verify);
    for (size_t i = 0; i < sizeof(verified); ++i)
      if (digest[i * 2] != HEX_DIGITS[verified[i] >> 4] || digest[i * 2 + 1] != HEX_DIGITS[verified[i] & 15])
        return StoreResult::Corrupt;
    const auto indexResult = addIndexOwner(_pendingBookKey.data(), digest, expectedBytes);
    return indexResult;
  }
  if (!Storage.rename(staging.c_str(), finalPath.c_str())) return StoreResult::IoError;
  const auto indexResult = addIndexOwner(_pendingBookKey.data(), digest, expectedBytes);
  if (indexResult != StoreResult::Ok) Storage.remove(finalPath.c_str());
  return indexResult;
}

void SerialStore::abortArtifact() {
  if (_stageOpen) {
    _staging.close();
    mbedtls_sha256_free(&_hashContext);
  }
  _stageOpen = false;
  _stagedBytes = 0;
  Storage.remove((std::string(ROOT) + "/staging/current.part").c_str());
}

StoreResult SerialStore::openArtifact(const char* digest, HalFile& file) const {
  if (!isDigest(digest)) return StoreResult::InvalidArgument;
  const std::string path = objectPath(digest);
  if (!Storage.openFileForRead(MODULE, path, file)) return StoreResult::NotFound;
  return StoreResult::Ok;
}

StoreResult SerialStore::pinArtifact(const char* bookKey, const char* digest) {
  if (!isDigest(bookKey) || !isDigest(digest)) return StoreResult::InvalidArgument;
  if (_pinnedDigest[0] && std::strcmp(_pinnedDigest.data(), digest) != 0) return StoreResult::ProtectedData;
  HalFile checked;
  if (!Storage.openFileForRead(MODULE, objectPath(digest), checked)) return StoreResult::NotFound;
  const uint64_t bytes = checked.fileSize64();
  if (bytes > MAX_ARTIFACT_BYTES || !validateEpub(checked, static_cast<uint32_t>(bytes)) || !checked.seek64(0))
    return StoreResult::Corrupt;
  if (_stageOpen) return StoreResult::ProtectedData;
  mbedtls_sha256_init(&_hashContext);
  mbedtls_sha256_starts(&_hashContext, 0);
  while (checked.available() > 0) {
    const int got = checked.read(_ioBuffer.data(), _ioBuffer.size());
    if (got <= 0) {
      mbedtls_sha256_free(&_hashContext);
      return StoreResult::IoError;
    }
    mbedtls_sha256_update(&_hashContext, _ioBuffer.data(), got);
  }
  uint8_t actual[32], expected[32];
  mbedtls_sha256_finish(&_hashContext, actual);
  mbedtls_sha256_free(&_hashContext);
  if (!decodeHex(digest, expected, 32) || std::memcmp(actual, expected, 32)) return StoreResult::Corrupt;
  checked.close();
  size_t length = 0;
  if (!_indexBuffer || loadIndex(_indexBuffer.get(), INDEX_CAPACITY, length) != StoreResult::Ok)
    return StoreResult::Corrupt;
  auto* header = reinterpret_cast<IndexHeader*>(_indexBuffer.get());
  auto* entries = reinterpret_cast<IndexEntry*>(_indexBuffer.get() + sizeof(IndexHeader));
  uint8_t rawDigest[32], rawBook[32];
  decodeHex(digest, rawDigest, sizeof(rawDigest));
  decodeHex(bookKey, rawBook, sizeof(rawBook));
  for (uint16_t i = 0; i < header->count; ++i) {
    if (matchesOwner(entries[i], rawDigest, rawBook)) {
      entries[i].lastUse = ++header->clock;
      const auto saved = saveIndex(_indexBuffer.get(), length);
      if (saved != StoreResult::Ok) return saved;
      _pinnedDigest.fill(0);
      std::memcpy(_pinnedDigest.data(), digest, 65);
      return StoreResult::Ok;
    }
  }
  // A shared object can outlive this book's evicted ownership record.
  const auto admitted = evictToBudget(bytes, digest, bookKey, digest);
  if (admitted != StoreResult::Ok) return admitted;
  const auto added = addIndexOwner(bookKey, digest, static_cast<uint32_t>(bytes));
  if (added != StoreResult::Ok) return added;
  std::memcpy(_pinnedDigest.data(), digest, 65);
  return StoreResult::Ok;
}

void SerialStore::unpinArtifact(const char* digest) {
  if (digest && std::strcmp(_pinnedDigest.data(), digest) == 0) _pinnedDigest.fill(0);
}

StoreResult SerialStore::refreshLayoutAccounting(const char* bookKey, const char* digest) {
  if (!isDigest(bookKey) || !isDigest(digest) || !_indexBuffer) return StoreResult::InvalidArgument;
  size_t length = 0;
  if (loadIndex(_indexBuffer.get(), INDEX_CAPACITY, length) != StoreResult::Ok) return StoreResult::Corrupt;
  auto* header = reinterpret_cast<IndexHeader*>(_indexBuffer.get());
  auto* entries = reinterpret_cast<IndexEntry*>(_indexBuffer.get() + sizeof(IndexHeader));
  uint8_t rawDigest[32], rawBook[32];
  decodeHex(digest, rawDigest, 32);
  decodeHex(bookKey, rawBook, 32);
  for (uint16_t i = 0; i < header->count; ++i) {
    if (!matchesOwner(entries[i], rawDigest, rawBook)) continue;
    uint16_t visited = 0;
    uint64_t bytes = 0;
    if (!treeBytes(derivedCacheRoot(digest), 0, visited, bytes) || bytes > UINT32_MAX) return StoreResult::TooLarge;
    entries[i].layoutBytes = static_cast<uint32_t>(bytes);
    entries[i].lastUse = ++header->clock;
    return saveIndex(_indexBuffer.get(), length);
  }
  return StoreResult::NotFound;
}

StoreResult SerialStore::addIndexOwner(const char* bookKey, const char* digest, const uint32_t objectBytes) {
  size_t length = 0;
  if (!isDigest(bookKey) || !isDigest(digest) || !_indexBuffer ||
      loadIndex(_indexBuffer.get(), INDEX_CAPACITY, length) != StoreResult::Ok)
    return StoreResult::Corrupt;
  auto* header = reinterpret_cast<IndexHeader*>(_indexBuffer.get());
  auto* entries = reinterpret_cast<IndexEntry*>(_indexBuffer.get() + sizeof(IndexHeader));
  uint8_t rawDigest[32], rawBook[32];
  decodeHex(digest, rawDigest, 32);
  decodeHex(bookKey, rawBook, 32);
  for (uint16_t i = 0; i < header->count; ++i) {
    if (matchesOwner(entries[i], rawDigest, rawBook)) {
      entries[i].objectBytes = objectBytes;
      entries[i].lastUse = ++header->clock;
      return saveIndex(_indexBuffer.get(), length);
    }
  }
  if (header->count >= MAX_INDEX_ENTRIES) return StoreResult::QuotaExceeded;
  IndexEntry& entry = entries[header->count++];
  std::memcpy(entry.digest, rawDigest, 32);
  std::memcpy(entry.bookKey, rawBook, 32);
  entry.objectBytes = objectBytes;
  entry.layoutBytes = 0;
  entry.lastUse = ++header->clock;
  length = sizeof(IndexHeader) + header->count * sizeof(IndexEntry);
  return saveIndex(_indexBuffer.get(), length);
}

StoreResult SerialStore::scanUsage(uint64_t& total, uint64_t& bookTotal, const char* bookKey) const {
  if (!isDigest(bookKey) || !_indexBuffer) return StoreResult::InvalidArgument;
  size_t length = 0;
  const auto result = loadIndex(_indexBuffer.get(), INDEX_CAPACITY, length);
  if (result != StoreResult::Ok) return result;
  total = bookTotal = 0;
  const auto* header = reinterpret_cast<const IndexHeader*>(_indexBuffer.get());
  const auto* entries = reinterpret_cast<const IndexEntry*>(_indexBuffer.get() + sizeof(IndexHeader));
  uint8_t rawBook[32];
  decodeHex(bookKey, rawBook, 32);
  for (uint16_t i = 0; i < header->count; ++i) {
    const uint64_t charge = static_cast<uint64_t>(entries[i].objectBytes) + entries[i].layoutBytes;
    total += charge;
    if (std::memcmp(entries[i].bookKey, rawBook, 32) == 0) bookTotal += charge;
  }
  return StoreResult::Ok;
}

StoreResult SerialStore::evictToBudget(const uint64_t bytesNeeded, const char* protectedDigest, const char* bookKey,
                                       const char* incomingDigest) {
  if (!_indexBuffer || (protectedDigest && !isDigest(protectedDigest)) || (bookKey && !isDigest(bookKey)) ||
      (incomingDigest && !isDigest(incomingDigest)))
    return StoreResult::InvalidArgument;
  size_t length = 0;
  auto result = loadIndex(_indexBuffer.get(), INDEX_CAPACITY, length);
  if (result != StoreResult::Ok) return result;
  auto* header = reinterpret_cast<IndexHeader*>(_indexBuffer.get());
  auto* entries = reinterpret_cast<IndexEntry*>(_indexBuffer.get() + sizeof(IndexHeader));
  uint8_t protectedRaw[32]{}, bookRaw[32]{};
  uint8_t incomingRaw[32]{};
  if (protectedDigest) decodeHex(protectedDigest, protectedRaw, 32);
  if (bookKey) decodeHex(bookKey, bookRaw, 32);
  if (incomingDigest) decodeHex(incomingDigest, incomingRaw, 32);
  bool hasIncomingOwner = false;
  if (incomingDigest && bookKey)
    for (uint16_t i = 0; i < header->count; ++i)
      if (matchesOwner(entries[i], incomingRaw, bookRaw)) hasIncomingOwner = true;
  // The incoming object is charged while staging exists, even when another owner already
  // references the same content-addressed object.
  const uint64_t additionalBytes = bytesNeeded;
  auto usage = [&]() {
    uint64_t global = 0, perBook = 0;
    for (uint16_t i = 0; i < header->count; ++i) {
      const uint64_t bytes = static_cast<uint64_t>(entries[i].objectBytes) + entries[i].layoutBytes;
      global += bytes;
      if (bookKey && std::memcmp(entries[i].bookKey, bookRaw, 32) == 0) perBook += bytes;
    }
    return std::pair<uint64_t, uint64_t>{global, perBook};
  };
  for (;;) {
    const auto [global, perBook] = usage();
    const bool fitsGlobal = additionalBytes <= _limits.globalBytes && global <= _limits.globalBytes - additionalBytes;
    const bool fitsBook =
        !bookKey || (additionalBytes <= _limits.perBookBytes && perBook <= _limits.perBookBytes - additionalBytes);
    const bool fitsIndex = !incomingDigest || hasIncomingOwner || header->count < MAX_INDEX_ENTRIES;
    if (fitsGlobal && fitsBook && fitsIndex) break;
    int victim = -1;
    for (uint16_t i = 0; i < header->count; ++i) {
      char entryHex[65];
      for (size_t b = 0; b < 32; ++b) {
        entryHex[b * 2] = HEX_DIGITS[entries[i].digest[b] >> 4];
        entryHex[b * 2 + 1] = HEX_DIGITS[entries[i].digest[b] & 15];
      }
      entryHex[64] = 0;
      if (_pinnedDigest[0] && std::strcmp(_pinnedDigest.data(), entryHex) == 0) continue;
      if (protectedDigest && std::strcmp(protectedDigest, entryHex) == 0) continue;
      if (bookKey && std::memcmp(entries[i].bookKey, bookRaw, 32) != 0 && fitsGlobal && fitsIndex) continue;
      if (victim < 0 || entries[i].lastUse < entries[victim].lastUse) victim = i;
    }
    if (victim < 0) return StoreResult::QuotaExceeded;
    const IndexEntry removed = entries[victim];
    const bool lastOwner = std::none_of(entries, entries + header->count, [&](const IndexEntry& entry) {
      return &entry != &entries[victim] && std::memcmp(entry.digest, removed.digest, 32) == 0;
    });
    if (lastOwner) {
      char hex[65];
      for (size_t b = 0; b < 32; ++b) {
        hex[b * 2] = HEX_DIGITS[removed.digest[b] >> 4];
        hex[b * 2 + 1] = HEX_DIGITS[removed.digest[b] & 15];
      }
      hex[64] = 0;
      const std::string obj = objectPath(hex);
      const std::string layout = derivedCacheRoot(hex);
      uint16_t visited = 0;
      if (Storage.exists(obj.c_str()) && !Storage.remove(obj.c_str())) return StoreResult::IoError;
      if (Storage.exists(layout.c_str()) && !removeTree(layout, 0, visited)) return StoreResult::IoError;
    }
    std::memmove(entries + victim, entries + victim + 1, (header->count - victim - 1) * sizeof(IndexEntry));
    --header->count;
    length = sizeof(IndexHeader) + header->count * sizeof(IndexEntry);
    if (saveIndex(_indexBuffer.get(), length) != StoreResult::Ok) return StoreResult::IoError;
    if (incomingDigest && bookKey && matchesOwner(removed, incomingRaw, bookRaw)) hasIncomingOwner = false;
  }
  return StoreResult::Ok;
}

}  // namespace SerialReader
#endif
