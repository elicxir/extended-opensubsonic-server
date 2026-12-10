// SyncClient: one thread per client that owns the WebSocket (libcurl, CONNECT_ONLY).
// It reads with curl_ws_recv after select() says the socket is readable; other
// threads send with curl_ws_send. Both hold io_mutex while they touch the handle.
#include "eos/client/sync.h"

#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include "sync_message.h"

namespace eos::client {

using nlohmann::json;

namespace {

int64_t local_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

// The local side of the server's clock: a clock that does not jump when the system's
// is set (NTP, a change of time zone does not matter either).
int64_t steady_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

// How many of the latest estimates of the clocks' difference count.
constexpr size_t kClockSamples = 16;

bool curl_has_websockets() {
  static std::once_flag once;
  std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
  const curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
  for (const char* const* p = info->protocols; p && *p; ++p)
    if (std::strcmp(*p, "ws") == 0) return true;
  return false;
}

// Waits until the socket can be read (or written), at most `ms`. false on timeout.
bool wait_socket(curl_socket_t sock, bool for_write, long ms) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(sock, &set);
  timeval tv{ms / 1000, (ms % 1000) * 1000};
  int n = select(static_cast<int>(sock + 1), for_write ? nullptr : &set, for_write ? &set : nullptr, nullptr, &tv);
  return n > 0;
}

// The server pings every 30 s; this long without a frame means the connection is gone.
constexpr int64_t kSilenceMs = 75'000;
constexpr long kPollMs = 250;
constexpr int kMaxBackoffMs = 30'000;

}  // namespace

std::string session_url(const std::string& base_url) {
  std::string url = base_url;
  while (!url.empty() && url.back() == '/') url.pop_back();
  if (url.rfind("https://", 0) == 0)
    url = "wss://" + url.substr(8);
  else if (url.rfind("http://", 0) == 0)
    url = "ws://" + url.substr(7);
  return url + "/ext/session";
}

// ---- SyncState ----

std::optional<size_t> SyncState::current_index() const {
  if (!current_entry_id) return std::nullopt;
  for (size_t i = 0; i < queue.size(); ++i)
    if (queue[i].entry_id == *current_entry_id) return i;
  return std::nullopt;
}

const QueueEntry* SyncState::current() const {
  auto i = current_index();
  return i ? &queue[*i] : nullptr;
}

int64_t SyncState::position_at(int64_t server_time_ms) const {
  return playing ? position_ms + std::max<int64_t>(0, server_time_ms - at) : position_ms;
}

// ---- QueueOp ----

QueueOp QueueOp::replace(std::vector<std::string> track_ids, int current_index, int64_t position_ms) {
  QueueOp o;
  o.op = "replace";
  o.tracks = std::move(track_ids);
  o.index = current_index;
  o.position_ms = position_ms;
  return o;
}

QueueOp QueueOp::insert_after(std::vector<std::string> track_ids, std::string entry_id) {
  QueueOp o;
  o.op = "insert";
  o.tracks = std::move(track_ids);
  o.after_entry_id = std::move(entry_id);
  return o;
}

QueueOp QueueOp::insert_at(std::vector<std::string> track_ids, int index) {
  QueueOp o;
  o.op = "insert";
  o.tracks = std::move(track_ids);
  o.index = index;
  return o;
}

QueueOp QueueOp::append(std::vector<std::string> track_ids) {
  QueueOp o;
  o.op = "insert";
  o.tracks = std::move(track_ids);
  return o;
}

QueueOp QueueOp::remove(std::vector<std::string> entry_ids) {
  QueueOp o;
  o.op = "remove";
  o.entry_ids = std::move(entry_ids);
  return o;
}

QueueOp QueueOp::move(std::string entry_id, int to_index) {
  QueueOp o;
  o.op = "move";
  o.entry_ids = {std::move(entry_id)};
  o.index = to_index;
  return o;
}

QueueOp QueueOp::clear() {
  QueueOp o;
  o.op = "clear";
  return o;
}

// ---- SyncClient ----

struct SyncClient::Impl {
  Options server;
  SyncDeviceInfo device;
  SyncClient* owner = nullptr;

  std::thread thread;
  std::atomic<bool> running{false};  // the thread has not returned
  std::atomic<bool> stopping{false};
  std::mutex wait_mutex;  // for the wait between connection attempts
  std::condition_variable wake;

  mutable std::mutex mutex;  // state, status, clock
  SyncState state;
  SyncStatus status = SyncStatus::stopped;
  // server time - steady_ms(); until the server says, this machine's clock is taken
  int64_t clock_offset = local_ms() - steady_ms();
  std::deque<int64_t> clock_samples;  // the latest estimates of it, oldest first

  std::mutex io_mutex;   // the handle
  CURL* handle = nullptr;
  curl_socket_t sock = CURL_SOCKET_BAD;
  bool hello_sent = false;

  void run();
  bool connect_once(bool& answered);  // false: stop trying (refused key)
  void close_handle();
  bool send_text(const std::string& text);  // io_mutex held
  bool send(const json& message);
  void set_status(SyncStatus s);
  void notify(unsigned what);
  void receive(const std::string& text, bool& answered, bool& refused);
};

void SyncClient::Impl::set_status(SyncStatus s) {
  {
    std::lock_guard lock(mutex);
    if (status == s) return;
    status = s;
  }
  notify(sync_connection);
}

void SyncClient::Impl::notify(unsigned what) {
  if (!owner->on_change) return;
  SyncState copy;
  {
    std::lock_guard lock(mutex);
    copy = state;
  }
  owner->on_change(copy, what);
}

void SyncClient::Impl::close_handle() {
  std::lock_guard lock(io_mutex);
  if (!handle) return;
  if (hello_sent) {
    size_t sent = 0;
    curl_ws_send(handle, "", 0, &sent, 0, CURLWS_CLOSE);
  }
  curl_easy_cleanup(handle);
  handle = nullptr;
  sock = CURL_SOCKET_BAD;
  hello_sent = false;
}

bool SyncClient::Impl::send_text(const std::string& text) {
  if (!handle || !hello_sent) return false;
  const int64_t deadline = local_ms() + 5000;
  size_t offset = 0;
  while (offset < text.size() || text.empty()) {
    size_t sent = 0;
    CURLcode rc = curl_ws_send(handle, text.data() + offset, text.size() - offset, &sent, 0, CURLWS_TEXT);
    offset += sent;
    if (rc == CURLE_OK) {
      if (text.empty()) break;
      continue;
    }
    if (rc != CURLE_AGAIN || local_ms() > deadline) return false;
    wait_socket(sock, true, 100);
  }
  return true;
}

bool SyncClient::Impl::send(const json& message) {
  const std::string text = message.dump(-1, ' ', false, json::error_handler_t::replace);
  std::lock_guard lock(io_mutex);
  return send_text(text);
}

void SyncClient::Impl::receive(const std::string& text, bool& answered, bool& refused) {
  auto m = json::parse(text, nullptr, false);
  if (m.is_discarded() || !m.is_object()) return;
  sync_message::Applied applied;
  {
    std::lock_guard lock(mutex);
    try {
      applied = sync_message::apply(state, m);
    } catch (const json::exception&) {
      return;  // not what the protocol promises; leave the state as it was
    }
    if (applied.changes & sync_playback) {
      // `at` is no later than the server's clock when it sent this, so the largest
      // at - local time seen comes closest to the clocks' difference. Only the latest
      // count: when the server's clock is set, the estimate follows within a few.
      clock_samples.push_back(state.at - steady_ms());
      if (clock_samples.size() > kClockSamples) clock_samples.pop_front();
      clock_offset = *std::max_element(clock_samples.begin(), clock_samples.end());
    }
  }
  if (applied.error) {
    if (*applied.error == "Unauthorized") refused = true;
    if (owner->on_error) owner->on_error(*applied.error);
    return;
  }
  if (applied.changes & sync_queue) answered = true;
  if (answered) set_status(SyncStatus::connected);
  if (applied.changes) notify(applied.changes);
}

bool SyncClient::Impl::connect_once(bool& answered) {
  CURL* h = curl_easy_init();
  if (!h) return true;
  const std::string url = session_url(server.base_url);
  const std::string agent = server.client_name + " (libeos/" LIBEOS_VERSION ")";
  curl_slist* headers = curl_slist_append(nullptr, ("X-Api-Key: " + server.api_key).c_str());
  curl_easy_setopt(h, CURLOPT_URL, url.c_str());
  curl_easy_setopt(h, CURLOPT_CONNECT_ONLY, 2L);  // 2: WebSocket, after the upgrade
  curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "ws,wss");
  curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, server.connect_timeout_ms);
  curl_easy_setopt(h, CURLOPT_TCP_KEEPALIVE, 1L);
  curl_easy_setopt(h, CURLOPT_USERAGENT, agent.c_str());
  curl_easy_setopt(h, CURLOPT_HTTPHEADER, headers);
  CURLcode rc = curl_easy_perform(h);
  curl_slist_free_all(headers);
  if (rc != CURLE_OK) {
    curl_easy_cleanup(h);
    return true;
  }
  {
    std::lock_guard lock(io_mutex);
    handle = h;
    curl_easy_getinfo(h, CURLINFO_ACTIVESOCKET, &sock);
    hello_sent = true;  // lets send_text through for the hello itself
    auto hello = sync_message::hello(device, server.client_name).dump(-1, ' ', false, json::error_handler_t::replace);
    if (!send_text(hello)) {
      hello_sent = false;
      curl_easy_cleanup(handle);
      handle = nullptr;
      return true;
    }
  }
  {
    std::lock_guard lock(mutex);
    clock_samples.clear();
  }

  bool refused = false;
  int64_t last_frame = local_ms();
  std::string message;
  std::vector<char> buffer(64 * 1024);
  while (!stopping) {
    // Read everything libcurl has (it may hold frames that came with the upgrade).
    bool gone = false;
    for (;;) {
      size_t got = 0;
      const curl_ws_frame* meta = nullptr;
      CURLcode r;
      {
        std::lock_guard lock(io_mutex);
        r = curl_ws_recv(handle, buffer.data(), buffer.size(), &got, &meta);
      }
      if (r == CURLE_AGAIN) break;
      if (r != CURLE_OK || !meta) {
        gone = true;
        break;
      }
      last_frame = local_ms();
      if (meta->flags & CURLWS_CLOSE) {
        gone = true;
        break;
      }
      if (meta->flags & (CURLWS_PING | CURLWS_PONG)) continue;  // libcurl answers pings
      if (!(meta->flags & (CURLWS_TEXT | CURLWS_CONT))) continue;
      message.append(buffer.data(), got);
      if (meta->bytesleft == 0 && !(meta->flags & CURLWS_CONT)) {
        receive(message, answered, refused);
        message.clear();
        if (refused) break;
      }
    }
    if (refused) {
      close_handle();
      return false;
    }
    if (gone || local_ms() - last_frame > kSilenceMs) break;
    wait_socket(sock, false, kPollMs);
  }
  close_handle();
  return true;
}

void SyncClient::Impl::run() {
  int backoff_ms = 1000;
  while (!stopping) {
    set_status(SyncStatus::connecting);
    bool answered = false;
    if (!connect_once(answered)) {
      set_status(SyncStatus::unauthorized);
      return;
    }
    if (stopping) break;
    set_status(SyncStatus::connecting);
    if (answered) backoff_ms = 1000;  // it worked for a while: try again soon
    std::unique_lock lock(wait_mutex);
    wake.wait_for(lock, std::chrono::milliseconds(backoff_ms), [this] { return stopping.load(); });
    backoff_ms = (std::min)(backoff_ms * 2, kMaxBackoffMs);  // () against windows.h's min
  }
}

SyncClient::SyncClient(Options server, SyncDeviceInfo device) : impl_(std::make_unique<Impl>()) {
  while (!server.base_url.empty() && server.base_url.back() == '/') server.base_url.pop_back();
  impl_->server = std::move(server);
  impl_->device = std::move(device);
  impl_->owner = this;
}

SyncClient::~SyncClient() { stop(); }

void SyncClient::start() {
  if (impl_->running) return;
  if (impl_->thread.joinable()) impl_->thread.join();  // ended by itself (refused key)
  if (!curl_has_websockets()) {
    impl_->set_status(SyncStatus::unsupported);
    return;
  }
  impl_->stopping = false;
  impl_->running = true;
  impl_->thread = std::thread([this] {
    impl_->run();
    impl_->running = false;
  });
}

void SyncClient::stop() {
  if (!impl_->thread.joinable()) return;
  {
    std::lock_guard lock(impl_->wait_mutex);
    impl_->stopping = true;
  }
  impl_->wake.notify_all();
  impl_->thread.join();
  impl_->set_status(SyncStatus::stopped);
}

SyncStatus SyncClient::status() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->status;
}

SyncState SyncClient::state() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->state;
}

const std::string& SyncClient::device_id() const { return impl_->device.device_id; }

bool SyncClient::is_active() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->state.active_device_id && *impl_->state.active_device_id == impl_->device.device_id;
}

bool SyncClient::is_shared() const {
  std::lock_guard lock(impl_->mutex);
  for (const auto& d : impl_->state.devices)
    if (d.connected && d.id != impl_->device.device_id) return true;
  return false;
}

int64_t SyncClient::server_time() const {
  std::lock_guard lock(impl_->mutex);
  return steady_ms() + impl_->clock_offset;
}

int64_t SyncClient::position_now() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->state.position_at(steady_ms() + impl_->clock_offset);
}

bool SyncClient::edit(const std::vector<QueueOp>& ops) {
  if (ops.empty()) return true;
  return impl_->send(sync_message::edit(ops));
}
bool SyncClient::replace(std::vector<std::string> track_ids, int current_index, int64_t position_ms) {
  return edit({QueueOp::replace(std::move(track_ids), current_index, position_ms)});
}
bool SyncClient::append(std::vector<std::string> track_ids) { return edit({QueueOp::append(std::move(track_ids))}); }
bool SyncClient::insert_after(std::vector<std::string> track_ids, std::string entry_id) {
  return edit({QueueOp::insert_after(std::move(track_ids), std::move(entry_id))});
}
bool SyncClient::remove(std::vector<std::string> entry_ids) { return edit({QueueOp::remove(std::move(entry_ids))}); }
bool SyncClient::move(std::string entry_id, int to_index) {
  return edit({QueueOp::move(std::move(entry_id), to_index)});
}
bool SyncClient::clear() { return edit({QueueOp::clear()}); }

bool SyncClient::play() { return impl_->send(sync_message::control("play")); }
bool SyncClient::pause() { return impl_->send(sync_message::control("pause")); }
bool SyncClient::seek(int64_t position_ms) {
  return impl_->send(sync_message::control("seek", {{"positionMs", position_ms}}));
}
bool SyncClient::jump(const std::string& entry_id) {
  return impl_->send(sync_message::control("jump", {{"entryId", entry_id}}));
}
bool SyncClient::next() { return impl_->send(sync_message::control("next")); }
bool SyncClient::previous() { return impl_->send(sync_message::control("previous")); }
bool SyncClient::set_volume(int volume) {
  return impl_->send(sync_message::control("volume", {{"volume", std::clamp(volume, 0, 100)}}));
}
bool SyncClient::set_repeat(const std::string& mode) {
  return impl_->send(sync_message::control("repeat", {{"mode", mode}}));
}
bool SyncClient::set_muted(std::optional<bool> muted) {
  return impl_->send(muted ? sync_message::control("mute", {{"muted", *muted}}) : sync_message::control("mute"));
}
bool SyncClient::progress(const Progress& p) { return impl_->send(sync_message::progress(p)); }
bool SyncClient::transfer(const std::string& target_device_id) {
  return impl_->send(sync_message::transfer(target_device_id));
}

bool SyncClient::forget(const std::string& device_id) { return impl_->send(sync_message::forget(device_id)); }

}  // namespace eos::client
