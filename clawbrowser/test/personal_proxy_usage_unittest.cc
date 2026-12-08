#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "base/containers/span.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/numerics/byte_conversions.h"
#include "base/test/scoped_command_line.h"
#include "base/test/task_environment.h"
#include "base/uuid.h"
#include "clawbrowser/proxy/socks5_auth_proxy_bridge.h"
#include "net/base/address_list.h"
#include "net/base/io_buffer.h"
#include "net/base/ip_address.h"
#include "net/base/ip_endpoint.h"
#include "net/base/net_errors.h"
#include "net/base/network_handle.h"
#include "net/base/test_completion_callback.h"
#include "net/log/net_log_source.h"
#include "net/socket/socket_performance_watcher.h"
#include "net/socket/tcp_client_socket.h"
#include "net/socket/tcp_server_socket.h"
#include "net/traffic_annotation/network_traffic_annotation_test_helper.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace clawbrowser {
namespace {
using namespace std::string_view_literals;

// Reads and writes only on existing loopback sockets. The mock upstream
// answers the fixed exchange below and never opens a destination connection.
bool WriteBytes(net::StreamSocket& socket, std::string_view bytes) {
  while (!bytes.empty()) {
    auto buf = base::MakeRefCounted<net::StringIOBuffer>(std::string(bytes));
    net::TestCompletionCallback done;
    const int n = done.GetResult(socket.Write(
        buf.get(), buf->size(), done.callback(), TRAFFIC_ANNOTATION_FOR_TESTS));
    if (n <= 0) {
      return false;
    }
    bytes.remove_prefix(n);
  }
  return true;
}

bool ReadBytes(net::StreamSocket& socket, std::string_view expected) {
  while (!expected.empty()) {
    auto buf = base::MakeRefCounted<net::IOBufferWithSize>(expected.size());
    net::TestCompletionCallback done;
    const int n =
        done.GetResult(socket.Read(buf.get(), buf->size(), done.callback()));
    if (n <= 0 || !expected.starts_with(std::string_view(buf->data(), n))) {
      return false;
    }
    expected.remove_prefix(n);
  }
  return true;
}

TEST(PersonalProxyUsageTest,
     MatchesActualAuthenticatedUpstreamInBothDirections) {
  base::test::TaskEnvironment tasks(
      base::test::TaskEnvironment::MainThreadType::IO);
  base::FilePath temp;
  ASSERT_TRUE(base::GetTempDir(&temp));
  const auto token = base::Uuid::GenerateRandomV4().AsLowercaseString();
  base::ScopedTempDir dir;
  ASSERT_TRUE(dir.Set(temp.AppendASCII("nb-proxy-count-" + token)));
  base::test::ScopedCommandLine args;
  args.GetProcessCommandLine()->AppendSwitchASCII("personal-proxy-counter",
                                                  token);

  net::TCPServerSocket fixture(nullptr, net::NetLogSource());
  ASSERT_EQ(net::OK,
            fixture.Listen(net::IPEndPoint(net::IPAddress::IPv4Localhost(), 0),
                           1, std::nullopt));
  net::IPEndPoint local;
  ASSERT_EQ(net::OK, fixture.GetLocalAddress(&local));
  RuntimeProxyConfig cfg;
  cfg.scheme = "socks5";
  cfg.host = "127.0.0.1";
  cfg.port = local.port();
  cfg.username = "user";
  cfg.password = "pass";
  auto bridge = Socks5AuthProxyBridge::Start(cfg);
  ASSERT_TRUE(bridge.has_value()) << bridge.error();
  net::TCPClientSocket client(
      net::AddressList(net::IPEndPoint(net::IPAddress::IPv4Localhost(),
                                       (*bridge)->endpoint().port)),
      nullptr, nullptr, nullptr, net::NetLogSource(),
      net::handles::kInvalidNetworkHandle);
  net::TestCompletionCallback done;
  ASSERT_EQ(net::OK, done.GetResult(client.Connect(done.callback())));
  ASSERT_TRUE(WriteBytes(
      client, "CONNECT 127.0.0.1:443 HTTP/1.1\r\nHost: 127.0.0.1:443\r\n\r\n"));
  std::unique_ptr<net::StreamSocket> peer;
  ASSERT_EQ(net::OK, done.GetResult(fixture.Accept(&peer, done.callback())));

  uint64_t peer_received = 0, peer_sent = 0;
  const auto exchange = [&](std::string_view request,
                            std::string_view response) {
    if (!ReadBytes(*peer, request) || !WriteBytes(*peer, response)) {
      return false;
    }
    peer_received += request.size();
    peer_sent += response.size();
    return true;
  };
  ASSERT_TRUE(exchange("\x05\x01\x02"sv, "\x05\x02"sv));
  ASSERT_TRUE(exchange("\x01\x04user\x04pass"sv, "\x01\x00"sv));
  ASSERT_TRUE(exchange("\x05\x01\x00\x01\x7f\x00\x00\x01\x01\xbb"sv,
                       "\x05\x00\x00\x01\x7f\x00\x00\x01\x00\x01"sv));
  ASSERT_TRUE(ReadBytes(client, "HTTP/1.1 200 Connection Established\r\n\r\n"));
  const std::string upload(11300, 'u');
  const std::string download(23777, 'd');
  ASSERT_TRUE(WriteBytes(client, upload));
  ASSERT_TRUE(exchange(upload, download));
  ASSERT_TRUE(ReadBytes(client, download));
  peer->Disconnect();
  client.Disconnect();
  bridge->reset();

  uint64_t received = 0, sent = 0;
  base::FileEnumerator files(dir.GetPath(), false, base::FileEnumerator::FILES,
                             FILE_PATH_LITERAL("*.counts"));
  for (auto p = files.Next(); !p.empty(); p = files.Next()) {
    std::string data;
    ASSERT_TRUE(base::ReadFileToString(p, &data));
    ASSERT_EQ(16u, data.size());
    const auto bytes = base::as_byte_span(data);
    received += base::U64FromLittleEndian(bytes.first<8>());
    sent += base::U64FromLittleEndian(bytes.last<8>());
  }
  EXPECT_EQ(peer_sent, received);
  EXPECT_EQ(peer_received, sent);
}

}  // namespace
}  // namespace clawbrowser
