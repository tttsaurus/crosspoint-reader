#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "SerialStore.h"

using namespace SerialReader;
namespace fs = std::filesystem;
namespace {
std::vector<uint8_t> fixture() {
  std::ifstream stream(SERIAL_FIXTURE, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
std::string digestOf(const std::vector<uint8_t>& bytes) {
  uint8_t digest[32];
  mbedtls_sha256(bytes.data(), bytes.size(), digest, 0);
  constexpr char digits[] = "0123456789abcdef";
  std::string hex(64, '0');
  for (size_t i = 0; i < 32; ++i) {
    hex[i * 2] = digits[digest[i] >> 4];
    hex[i * 2 + 1] = digits[digest[i] & 15];
  }
  return hex;
}
class SerialStoreFault : public ::testing::Test {
 protected:
  void SetUp() override {
    Storage.root = fs::temp_directory_path() /
                   ("crosspoint-store-" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(Storage.root);
    fs::create_directories(Storage.root);
    Storage.failReplace = false;
    Storage.usedOverride = 0;
    HalFile::failWrite = false;
    HalMemory::fail = false;
  }
  void TearDown() override { fs::remove_all(Storage.root); }
  static StoreResult transfer(SerialStore& store, const std::string& owner, const std::vector<uint8_t>& bytes) {
    const auto digest = digestOf(bytes);
    auto result = store.beginArtifact(owner.c_str(), digest.c_str(), bytes.size());
    if (result != StoreResult::Ok) return result;
    result = store.writeArtifact(bytes.data(), bytes.size());
    return result == StoreResult::Ok ? store.commitArtifact(digest.c_str(), bytes.size()) : result;
  }
};
TEST_F(SerialStoreFault, AcceptsRealHostArtifactWithNamespacesAndLiteralUrl) {
  SerialStore store;
  ASSERT_EQ(store.recover(), StoreResult::Ok);
  const auto bytes = fixture();
  const auto owner = SerialStore::bookKeyForId("fixture:demo");
  ASSERT_EQ(transfer(store, owner, bytes), StoreResult::Ok);
  HalFile file;
  ASSERT_EQ(store.openArtifact(digestOf(bytes).c_str(), file), StoreResult::Ok);
  EXPECT_EQ(file.fileSize64(), bytes.size());
}
TEST_F(SerialStoreFault, RejectsWrongDigestAndZipCrc) {
  SerialStore store;
  ASSERT_EQ(store.recover(), StoreResult::Ok);
  auto bytes = fixture();
  const auto owner = SerialStore::bookKeyForId("fixture:demo");
  const auto digest = digestOf(bytes);
  ASSERT_EQ(store.beginArtifact(owner.c_str(), digest.c_str(), bytes.size()), StoreResult::Ok);
  bytes[50] ^= 1;
  ASSERT_EQ(store.writeArtifact(bytes.data(), bytes.size()), StoreResult::Ok);
  EXPECT_EQ(store.commitArtifact(digest.c_str(), bytes.size()), StoreResult::Corrupt);
  EXPECT_EQ(transfer(store, owner, bytes), StoreResult::Corrupt);
}
TEST_F(SerialStoreFault, RecoversPriorRecordAfterTornNewestGeneration) {
  SerialStore store;
  ASSERT_EQ(store.recover(), StoreResult::Ok);
  ASSERT_EQ(store.writeConfig(reinterpret_cast<const uint8_t*>("first"), 5), StoreResult::Ok);
  ASSERT_EQ(store.writeConfig(reinterpret_cast<const uint8_t*>("second"), 6), StoreResult::Ok);
  std::ofstream(Storage.resolve("/.crosspoint/serial/config.0"), std::ios::binary | std::ios::trunc) << "torn";
  std::string value;
  ASSERT_EQ(store.readConfig(value), StoreResult::Ok);
  EXPECT_EQ(value, "first");
  Storage.failReplace = true;
  EXPECT_NE(store.writeConfig(reinterpret_cast<const uint8_t*>("third"), 5), StoreResult::Ok);
  ASSERT_EQ(store.readConfig(value), StoreResult::Ok);
  EXPECT_EQ(value, "first");
}
TEST_F(SerialStoreFault, CleansStagingAndUnreferencedObjectAtRecovery) {
  SerialStore store;
  ASSERT_EQ(store.recover(), StoreResult::Ok);
  const auto bytes = fixture();
  const auto owner = SerialStore::bookKeyForId("fixture:demo");
  const auto digest = digestOf(bytes);
  ASSERT_EQ(transfer(store, owner, bytes), StoreResult::Ok);
  std::ofstream(Storage.resolve("/.crosspoint/serial/staging/current.part")) << "partial";
  const auto orphan = std::string(64, 'a');
  const auto path = Storage.resolve(SerialStore::artifactPath(orphan.c_str()));
  fs::create_directories(path.parent_path());
  std::ofstream(path) << "orphan";
  SerialStore rebooted;
  ASSERT_EQ(rebooted.recover(), StoreResult::Ok);
  EXPECT_FALSE(fs::exists(path));
  EXPECT_FALSE(Storage.exists("/.crosspoint/serial/staging/current.part"));
  HalFile file;
  EXPECT_EQ(rebooted.openArtifact(digest.c_str(), file), StoreResult::Ok);
}
TEST_F(SerialStoreFault, PreservesPinnedArtifactAndEvictsOtherOwner) {
  auto first = fixture();
  auto second = first;
  auto third = first;
  // ZIP timestamps do not affect content CRCs. Keep structure and content valid.
  second[10] ^= 1;
  third[10] ^= 2;
  CacheLimits limits;
  limits.globalBytes = first.size() * 2 + 16;
  limits.perBookBytes = limits.globalBytes;
  SerialStore store(limits);
  ASSERT_EQ(store.recover(), StoreResult::Ok);
  const auto a = SerialStore::bookKeyForId("a"), b = SerialStore::bookKeyForId("b"), c = SerialStore::bookKeyForId("c");
  ASSERT_EQ(transfer(store, a, first), StoreResult::Ok);
  ASSERT_EQ(store.pinArtifact(a.c_str(), digestOf(first).c_str()), StoreResult::Ok);
  ASSERT_EQ(transfer(store, b, second), StoreResult::Ok);
  ASSERT_EQ(transfer(store, c, third), StoreResult::Ok);
  HalFile file;
  EXPECT_EQ(store.openArtifact(digestOf(first).c_str(), file), StoreResult::Ok);
  file.close();
  EXPECT_EQ(store.openArtifact(digestOf(second).c_str(), file), StoreResult::NotFound);
  EXPECT_EQ(store.openArtifact(digestOf(third).c_str(), file), StoreResult::Ok);
}
TEST_F(SerialStoreFault, FailsClosedWhenPsramOrSdReserveIsUnavailable) {
  HalMemory::fail = true;
  SerialStore noMemory;
  EXPECT_EQ(noMemory.recover(), StoreResult::ResourceLow);
  HalMemory::fail = false;
  SerialStore store;
  ASSERT_EQ(store.recover(), StoreResult::Ok);
  Storage.usedOverride = Storage.sdTotalBytes() - 1024;
  EXPECT_EQ(transfer(store, SerialStore::bookKeyForId("b"), fixture()), StoreResult::QuotaExceeded);
}
TEST_F(SerialStoreFault, RejectsSameSizeCorruptionWhenPinning) {
  SerialStore store;
  ASSERT_EQ(store.recover(), StoreResult::Ok);
  const auto bytes = fixture();
  const auto owner = SerialStore::bookKeyForId("fixture:demo");
  const auto digest = digestOf(bytes);
  ASSERT_EQ(transfer(store, owner, bytes), StoreResult::Ok);
  {
    std::fstream file(Storage.resolve(SerialStore::artifactPath(digest.c_str())),
                      std::ios::in | std::ios::out | std::ios::binary);
    file.seekp(50);
    file.put('#');
  }
  EXPECT_EQ(store.pinArtifact(owner.c_str(), digest.c_str()), StoreResult::Corrupt);
}
TEST_F(SerialStoreFault, ProgressIsBoundedMonotonicAndBoundToItsBook) {
  SerialStore store;
  ASSERT_EQ(store.recover(), StoreResult::Ok);
  const auto owner = SerialStore::bookKeyForId("b");
  ProgressRecord progress;
  progress.bookId = "b";
  progress.chapterId = "1";
  progress.contentRevision = std::string(64, 'a');
  progress.sequence = 8;
  ASSERT_EQ(store.writeProgress(owner.c_str(), progress), StoreResult::Ok);
  progress.sequence = 7;
  EXPECT_EQ(store.writeProgress(owner.c_str(), progress), StoreResult::ProtectedData);
  progress.sequence = 9;
  progress.textOffset = 262145;
  EXPECT_EQ(store.writeProgress(owner.c_str(), progress), StoreResult::InvalidArgument);
  progress.textOffset = 0;
  EXPECT_EQ(store.writeProgress(SerialStore::bookKeyForId("other").c_str(), progress), StoreResult::InvalidArgument);
}
TEST_F(SerialStoreFault, ReaccountsLayoutAndRemovesOrphansAfterPowerLoss) {
  SerialStore store;
  ASSERT_EQ(store.recover(), StoreResult::Ok);
  const auto bytes = fixture();
  const auto owner = SerialStore::bookKeyForId("fixture:demo");
  const auto digest = digestOf(bytes);
  ASSERT_EQ(transfer(store, owner, bytes), StoreResult::Ok);
  const auto layout = Storage.resolve(SerialStore::derivedCacheRoot(digest.c_str()));
  fs::create_directories(layout);
  std::ofstream(layout / "partial.bin") << std::string(4096, 'x');
  const auto orphan = Storage.resolve(SerialStore::derivedCacheRoot(std::string(64, 'a').c_str()));
  fs::create_directories(orphan);
  std::ofstream(orphan / "old.bin") << "old";
  std::ofstream(Storage.resolve("/.crosspoint/serial/config.0.tmp")) << "uncommitted";
  SerialStore rebooted;
  ASSERT_EQ(rebooted.recover(), StoreResult::Ok);
  EXPECT_FALSE(fs::exists(orphan));
  EXPECT_FALSE(Storage.exists("/.crosspoint/serial/config.0.tmp"));
  EXPECT_EQ(rebooted.evictToBudget(rebooted.limits().globalBytes - bytes.size()), StoreResult::Ok);
  HalFile file;
  EXPECT_EQ(rebooted.openArtifact(digest.c_str(), file), StoreResult::NotFound);
}
}  // namespace
