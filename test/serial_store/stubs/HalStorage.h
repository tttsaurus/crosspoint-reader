#pragma once
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

class HalFile {
 public:
  static inline bool failWrite = false;
  static inline bool failClose = false;
  HalFile() = default;
  explicit HalFile(std::filesystem::path path, bool write = false) : path_(std::move(path)) {
    std::error_code error;
    directory_ = std::filesystem::is_directory(path_, error);
    if (directory_) {
      for (const auto& item : std::filesystem::directory_iterator(path_)) children_.push_back(item.path());
      std::sort(children_.begin(), children_.end());
      opened_ = true;
    } else {
      stream_ = std::make_shared<std::fstream>(
          path_,
          write ? std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc : std::ios::binary | std::ios::in);
      opened_ = stream_->is_open();
    }
  }
  explicit operator bool() const { return opened_; }
  bool isDirectory() const { return directory_; }
  bool isOpen() const { return opened_; }
  uint64_t fileSize64() const {
    std::error_code e;
    return opened_ && !directory_ ? std::filesystem::file_size(path_, e) : 0;
  }
  size_t size() const { return fileSize64(); }
  size_t position() const { return pos_; }
  int available() const { return opened_ ? int(fileSize64() - std::min<uint64_t>(fileSize64(), pos_)) : 0; }
  bool seek64(uint64_t pos) {
    if (!opened_ || pos > fileSize64()) return false;
    pos_ = pos;
    return true;
  }
  bool seekCur(int64_t offset) { return offset >= -int64_t(pos_) && seek64(pos_ + offset); }
  int read(void* data, size_t count) {
    if (!opened_ || !stream_) return -1;
    stream_->clear();
    stream_->seekg(pos_);
    stream_->read(static_cast<char*>(data), count);
    const auto got = stream_->gcount();
    pos_ += got;
    return int(got);
  }
  size_t write(const uint8_t* data, size_t count) {
    if (!opened_ || !stream_ || failWrite) return 0;
    stream_->clear();
    stream_->seekp(pos_);
    stream_->write(reinterpret_cast<const char*>(data), count);
    if (!*stream_) return 0;
    pos_ += count;
    return count;
  }
  bool flush() {
    if (stream_) stream_->flush();
    return true;
  }
  bool close() {
    flush();
    stream_.reset();
    opened_ = false;
    return !failClose;
  }
  bool getName(char* out, size_t capacity) const {
    const auto name = path_.filename().string();
    if (name.size() >= capacity) return false;
    std::memcpy(out, name.c_str(), name.size() + 1);
    return true;
  }
  HalFile openNextFile() { return next_ < children_.size() ? HalFile(children_[next_++]) : HalFile(); }

 private:
  std::filesystem::path path_;
  std::shared_ptr<std::fstream> stream_;
  std::vector<std::filesystem::path> children_;
  size_t pos_ = 0, next_ = 0;
  bool opened_ = false, directory_ = false;
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }
  std::filesystem::path root;
  bool failReplace = false;
  uint64_t usedOverride = 0;
  std::filesystem::path resolve(const std::string& name) const {
    return root / std::filesystem::path(name).relative_path();
  }
  bool exists(const char* path) const { return std::filesystem::exists(resolve(path)); }
  bool ensureDirectoryExists(const char* path) {
    std::error_code e;
    std::filesystem::create_directories(resolve(path), e);
    return !e;
  }
  HalFile open(const char* path) { return HalFile(resolve(path)); }
  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    file = HalFile(resolve(path));
    return bool(file);
  }
  bool openFileForWrite(const char*, const std::string& path, HalFile& file) {
    file = HalFile(resolve(path), true);
    return bool(file);
  }
  bool remove(const char* path) {
    std::error_code e;
    const bool removed = std::filesystem::remove(resolve(path), e);
    return removed && !e;
  }
  bool rmdir(const char* path) { return remove(path); }
  bool rename(const char* from, const char* to) {
    std::error_code e;
    std::filesystem::rename(resolve(from), resolve(to), e);
    return !e;
  }
  bool replaceFile(const char* from, const char* to) { return !failReplace && rename(from, to); }
  uint64_t sdTotalBytes() const { return 1024ULL * 1024 * 1024; }
  bool sdUsedBytes(uint64_t& out) const {
    out = usedOverride;
    for (const auto& item : std::filesystem::recursive_directory_iterator(root))
      if (item.is_regular_file()) out += item.file_size();
    return true;
  }
};
#define Storage HalStorage::getInstance()
