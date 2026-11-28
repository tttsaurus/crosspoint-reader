#include <gtest/gtest.h>

#include "SerialTransport.h"
using namespace SerialReader;
namespace {
class SerialWire : public ::testing::Test {
 protected:
  SerialTransport transport;
  std::string output;
  Config config{"100.80.1.2", 8765, "device-secret"};
  void SetUp() override {
    FakeLink::reset();
    HalMemory::fail = false;
  }
  void TearDown() override {
    FakeLink::stopFail = false;
    EXPECT_TRUE(transport.stop());
  }
  RequestResult get(RequestLimits limits = {}, CancelCheck cancel = {}) {
    ResponseSink sink{[](void* ctx, const uint8_t* data, size_t size) {
                        static_cast<std::string*>(ctx)->append(reinterpret_cast<const char*>(data), size);
                        return true;
                      },
                      &output};
    return transport.request(HttpMethod::Get, "/v1/capabilities", nullptr, 0, limits, cancel, sink);
  }
};
TEST_F(SerialWire, RefusesNonTailnetAndPsramFailureBeforeStarting) {
  config.serverHost = "192.168.1.2";
  EXPECT_FALSE(transport.start(config));
  EXPECT_EQ(FakeLink::starts, 0);
  config.serverHost = "100.80.1.2";
  HalMemory::fail = true;
  EXPECT_FALSE(transport.start(config));
  EXPECT_EQ(FakeLink::starts, 0);
}
TEST_F(SerialWire, ReadsFixedLengthAndAddsBearer) {
  FakeLink::reset("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello");
  ASSERT_TRUE(transport.start(config));
  const auto result = get();
  EXPECT_TRUE(result);
  EXPECT_EQ(result.bodyBytes, 5u);
  EXPECT_EQ(output, "hello");
  EXPECT_NE(FakeLink::request.find("Authorization: Bearer device-secret\r\n"), std::string::npos);
}
TEST_F(SerialWire, ReadsChunkedAndBoundedTrailers) {
  FakeLink::reset(
      "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nhe\r\n3\r\nllo\r\n0\r\nX-End: yes\r\n\r\n");
  ASSERT_TRUE(transport.start(config));
  const auto result = get();
  EXPECT_TRUE(result);
  EXPECT_TRUE(result.chunked);
  EXPECT_EQ(output, "hello");
}
TEST_F(SerialWire, RejectsConflictingLengthsAndRedirectsAndShortStatus) {
  ASSERT_TRUE(transport.start(config));
  for (const auto* response :
       {"HTTP/1.1 200 OK\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\nx",
        "HTTP/1.1 302 Found\r\nLocation: http://other\r\nContent-Length: 0\r\n\r\n", "HTTP/1.1 \r\n\r\n"}) {
    FakeLink::reset(response);
    EXPECT_FALSE(get());
  }
}
TEST_F(SerialWire, EnforcesBodyAndHeaderBounds) {
  ASSERT_TRUE(transport.start(config));
  FakeLink::reset("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n");
  EXPECT_EQ(get({99, 10000, 5000}).error, TransportError::BodyTooLarge);
  FakeLink::reset("HTTP/1.1 200 OK\r\nX-Big: " + std::string(1024, 'x') + "\r\n\r\n");
  EXPECT_EQ(get().error, TransportError::HeaderTooLarge);
}
TEST_F(SerialWire, CancelsAndTimesOutWithoutWaitingForever) {
  ASSERT_TRUE(transport.start(config));
  EXPECT_EQ(get({}, {[](void*) { return true; }, nullptr}).error, TransportError::Cancelled);
  FakeLink::stall = true;
  EXPECT_EQ(get({100, 20, 10}).error, TransportError::DeadlineExceeded);
}
TEST_F(SerialWire, RetainsLeaseUntilStopCompletes) {
  ASSERT_TRUE(transport.start(config));
  FakeLink::stopFail = true;
  EXPECT_FALSE(transport.stop());
  EXPECT_TRUE(transport.isStarted());
  EXPECT_FALSE(SerialTransport::forgetTailnet());
  FakeLink::stopFail = false;
  EXPECT_TRUE(transport.stop());
  EXPECT_TRUE(SerialTransport::forgetTailnet());
}
}  // namespace
