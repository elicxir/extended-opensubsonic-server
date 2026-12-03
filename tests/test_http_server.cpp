// Runs the real Drogon server and has clients reset the connection in the middle of
// large responses (a file, as /rest/stream and getCoverArt send, and a chunked stream,
// as transcoding sends). This is what makes trantor log
//   FATAL ... no writing but write callback called - TcpConnectionImpl.cc
// The server must keep answering afterwards, and the line must not reach the log as
// FATAL.
#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <string>
#include <thread>

#include "fixtures.h"
#include "http/server.h"
#include "media/transcode.h"

namespace {

using namespace std::chrono_literals;

constexpr size_t kBig = 32 * 1024 * 1024;

int free_port() {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr);
  socklen_t len = sizeof addr;
  getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
  close(fd);
  return ntohs(addr.sin_port);
}

int connect_to(int port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  int small = 4096;  // keep the server's writes pending
  setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &small, sizeof small);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(static_cast<uint16_t>(port));
  if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
    close(fd);
    return -1;
  }
  return fd;
}

void send_get(int fd, const std::string& path) {
  auto req = "GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n";
  ASSERT_EQ(send(fd, req.data(), req.size(), 0), static_cast<ssize_t>(req.size()));
}

// A full request on a fresh connection; returns the response head and body read so far.
std::string get(int port, const std::string& path) {
  int fd = connect_to(port);
  if (fd < 0) return {};
  timeval tv{2, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  auto req = "GET " + path + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
  send(fd, req.data(), req.size(), 0);
  std::string out;
  char buf[4096];
  ssize_t n;
  while ((n = recv(fd, buf, sizeof buf, 0)) > 0) out.append(buf, static_cast<size_t>(n));
  close(fd);
  return out;
}

// Starts reading a large response, then resets the connection (RST, not FIN) while
// the server still has data queued.
void reset_mid_response(int port, const std::string& path) {
  int fd = connect_to(port);
  ASSERT_GE(fd, 0);
  send_get(fd, path);
  char buf[16384];
  size_t got = 0;
  while (got < 64 * 1024) {
    auto n = recv(fd, buf, sizeof buf, 0);
    ASSERT_GT(n, 0) << "response ended early";
    got += static_cast<size_t>(n);
  }
  std::this_thread::sleep_for(20ms);  // let the server fill the socket and wait to write
  linger lg{1, 0};
  setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
  close(fd);
}

class Chunks : public eos::media::StreamSource {
 public:
  void run(const std::function<bool(const char*, size_t)>& sink) override {
    std::string chunk(64 * 1024, 'x');
    for (size_t sent = 0; sent < kBig; sent += chunk.size())
      if (!sink(chunk.data(), chunk.size())) return;
  }
};

}  // namespace

TEST(HttpServer, KnowsTheClientGoneLine) {
  EXPECT_TRUE(eos::http::is_client_gone_during_write(
      "20261129 01:18:37.829064 UTC 34 FATAL Invalid argument (errno=22) no writing but write callback "
      "called - TcpConnectionImpl.cc:255\n"));
  EXPECT_FALSE(eos::http::is_client_gone_during_write(
      "20261129 01:18:37.829064 UTC 34 ERROR Address already in use (errno=98) , Bind address failed\n"));
}

TEST(HttpServer, SurvivesClientsResettingMidResponse) {
  eos::test::TempDir dir;
  auto file = dir.path() / "big.bin";
  {
    std::ofstream out(file, std::ios::binary);
    std::string block(1024 * 1024, 'a');
    for (size_t i = 0; i < kBig / block.size(); ++i) out << block;
  }

  std::vector<eos::http::Route> routes = {
      {"/ping", [](const eos::api::Request&) {
         eos::api::Response r;
         r.body = "pong";
         return r;
       }},
      {"/file", [&](const eos::api::Request&) {
         eos::api::Response r;
         r.content_type = "application/octet-stream";
         r.file = file;
         r.length = static_cast<int64_t>(kBig);
         return r;
       }},
      {"/chunks", [](const eos::api::Request&) {
         eos::api::Response r;
         r.content_type = "application/octet-stream";
         r.stream = std::make_shared<Chunks>();
         return r;
       }},
  };
  int port = free_port();
  auto scratch = dir.path() / "scratch";
  std::filesystem::create_directories(scratch);
  std::thread server([&] { eos::http::run(routes, "127.0.0.1:" + std::to_string(port), 4, scratch.string()); });

  bool up = false;
  for (int i = 0; i < 100 && !up; ++i) {
    up = get(port, "/ping").find("pong") != std::string::npos;
    if (!up) std::this_thread::sleep_for(50ms);
  }
  ASSERT_TRUE(up) << "server did not start";

  for (int i = 0; i < 20; ++i) {
    reset_mid_response(port, "/file");
    reset_mid_response(port, "/chunks");
  }
  std::this_thread::sleep_for(200ms);

  auto pong = get(port, "/ping");
  EXPECT_NE(pong.find("200"), std::string::npos) << pong;
  EXPECT_NE(pong.find("pong"), std::string::npos) << pong;
  // The resets did reach trantor's "no writing" path (the crash look-alike), and
  // were kept out of the log.
  EXPECT_GT(eos::http::client_gone_during_write_count(), 0u);

  eos::http::stop();
  server.join();
}
