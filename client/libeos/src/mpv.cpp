// Mpv: the process, its IPC connection and one thread that reads mpv's messages
// (and asks for the position every 200 ms). Commands are written from any thread.
#include "eos/client/mpv.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#endif

namespace eos::client {

using nlohmann::json;
namespace fs = std::filesystem;

namespace {

constexpr int kTimePos = 1;  // request id of the position poll
constexpr int kPollMs = 200;

std::atomic<int> instance_counter{0};

std::string env(const char* name) {
  const char* v = std::getenv(name);
  return v ? v : "";
}

#ifdef _WIN32
std::wstring widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

// One argument for CreateProcess's command line (the rules of CommandLineToArgvW).
std::wstring quote(const std::wstring& arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) return arg;
  std::wstring out = L"\"";
  size_t slashes = 0;
  for (wchar_t c : arg) {
    if (c == L'\\') {
      ++slashes;
    } else if (c == L'"') {
      out.append(slashes * 2 + 1, L'\\');
      out += c;
      slashes = 0;
      continue;
    } else {
      slashes = 0;
    }
    out += c;
  }
  out.append(slashes, L'\\');
  return out + L"\"";
}

// mpv must not outlive the application (and keep the audio device), however it ends.
HANDLE kill_on_close_job() {
  static HANDLE job = [] {
    HANDLE h = CreateJobObjectW(nullptr, nullptr);
    if (h) {
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
      limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      SetInformationJobObject(h, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    }
    return h;  // open for the life of the process; Windows closes it at exit
  }();
  return job;
}
#endif

}  // namespace

std::string Mpv::find_executable() {
  if (auto e = env("EOS_MPV"); !e.empty() && fs::exists(e)) return e;
#ifdef _WIN32
  const char sep = ';';
  const char* name = "mpv.exe";
#else
  const char sep = ':';
  const char* name = "mpv";
#endif
  const std::string path = env("PATH");
  size_t start = 0;
  while (start <= path.size()) {
    size_t end = path.find(sep, start);
    if (end == std::string::npos) end = path.size();
    if (end > start) {
      fs::path candidate = fs::path(path.substr(start, end - start)) / name;
      std::error_code ec;
      if (fs::is_regular_file(candidate, ec)) return candidate.string();
    }
    start = end + 1;
  }
  return {};
}

struct Mpv::Impl {
  Mpv* owner = nullptr;
  MpvOptions options;

  mutable std::mutex mutex;  // everything below but the handles
  std::string problem;
  bool connected = false;
  std::vector<std::string> waiting;  // lines written before the connection was open
  bool loaded = false;               // a track is loaded
  bool has_next = false;             // a second playlist entry is queued
  double position = 0, duration = 0;
  std::vector<AudioDevice> devices;
  std::function<void()> devices_changed;

  std::mutex write_mutex;
  std::atomic<bool> stopping{false};
  std::thread reader;
  std::string ipc_path;

#ifdef _WIN32
  HANDLE process = nullptr;
  HANDLE pipe = INVALID_HANDLE_VALUE;
  HANDLE write_event = nullptr;
#else
  pid_t pid = -1;
  int fd = -1;
#endif

  bool spawn(const std::string& exe, const std::vector<std::string>& args);
  bool connect_ipc();  // tries for a few seconds
  bool write_raw(const std::string& line);
  bool read_some(std::string& into);  // waits up to kPollMs; false when the connection is gone
  bool process_alive();
  void close_ipc();
  void end_process();

  void send(const json& command, int request_id = 0);
  void run();
  void on_line(const std::string& line);
  void fail(const std::string& text);
};

// ---- the process and the pipe ----

#ifdef _WIN32

bool Mpv::Impl::spawn(const std::string& exe, const std::vector<std::string>& args) {
  std::wstring cmd = quote(widen(exe));
  for (const auto& a : args) cmd += L" " + quote(widen(a));
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::wstring wexe = widen(exe);
  if (!CreateProcessW(wexe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                      nullptr, nullptr, &si, &pi))
    return false;
  if (HANDLE job = kill_on_close_job()) AssignProcessToJobObject(job, pi.hProcess);
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  process = pi.hProcess;
  return true;
}

bool Mpv::Impl::process_alive() { return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT; }

bool Mpv::Impl::connect_ipc() {
  const std::wstring name = widen(ipc_path);
  for (int i = 0; i < 100 && !stopping; ++i) {  // mpv opens the pipe a moment after it starts
    HANDLE h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      pipe = h;
      write_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      return true;
    }
    if (!process_alive()) return false;
    Sleep(100);
  }
  return false;
}

bool Mpv::Impl::write_raw(const std::string& line) {
  std::lock_guard lock(write_mutex);
  if (pipe == INVALID_HANDLE_VALUE) return false;
  OVERLAPPED ov{};
  ov.hEvent = write_event;
  ResetEvent(write_event);
  DWORD written = 0;
  if (!WriteFile(pipe, line.data(), static_cast<DWORD>(line.size()), nullptr, &ov) &&
      GetLastError() != ERROR_IO_PENDING)
    return false;
  return GetOverlappedResult(pipe, &ov, &written, TRUE) && written == line.size();
}

bool Mpv::Impl::read_some(std::string& into) {
  // One read stays pending across calls until it completes.
  static thread_local OVERLAPPED ov{};
  static thread_local HANDLE event = nullptr;
  static thread_local bool pending = false;
  static thread_local char buffer[16 * 1024];
  if (!event) event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!pending) {
    ov = OVERLAPPED{};
    ov.hEvent = event;
    ResetEvent(event);
    if (!ReadFile(pipe, buffer, sizeof(buffer), nullptr, &ov)) {
      if (GetLastError() != ERROR_IO_PENDING) return false;
    }
    pending = true;
  }
  DWORD wait = WaitForSingleObject(event, kPollMs);
  if (wait == WAIT_TIMEOUT) return true;
  pending = false;
  DWORD got = 0;
  if (!GetOverlappedResult(pipe, &ov, &got, FALSE)) return false;
  into.append(buffer, got);
  return true;
}

void Mpv::Impl::close_ipc() {
  std::lock_guard lock(write_mutex);
  if (pipe != INVALID_HANDLE_VALUE) {
    CancelIoEx(pipe, nullptr);
    CloseHandle(pipe);
    pipe = INVALID_HANDLE_VALUE;
  }
  if (write_event) {
    CloseHandle(write_event);
    write_event = nullptr;
  }
}

void Mpv::Impl::end_process() {
  if (!process) return;
  if (WaitForSingleObject(process, 1500) == WAIT_TIMEOUT) TerminateProcess(process, 1);
  CloseHandle(process);
  process = nullptr;
}

#else

bool Mpv::Impl::spawn(const std::string& exe, const std::vector<std::string>& args) {
  std::vector<std::string> all{exe};
  all.insert(all.end(), args.begin(), args.end());
  std::vector<char*> argv;
  for (auto& a : all) argv.push_back(a.data());
  argv.push_back(nullptr);
  const pid_t parent = getpid();
  pid_t child = fork();
  if (child < 0) return false;
  if (child == 0) {
#ifdef __linux__
    prctl(PR_SET_PDEATHSIG, SIGTERM);  // mpv must not outlive the application
    if (getppid() != parent) _exit(1);
#endif
    int null = open("/dev/null", O_RDWR);
    if (null >= 0) {
      dup2(null, 0);
      dup2(null, 1);
      dup2(null, 2);
    }
    execvp(argv[0], argv.data());
    _exit(127);
  }
  (void)parent;
  pid = child;
  return true;
}

bool Mpv::Impl::process_alive() { return pid > 0 && waitpid(pid, nullptr, WNOHANG) == 0; }

bool Mpv::Impl::connect_ipc() {
  for (int i = 0; i < 100 && !stopping; ++i) {
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", ipc_path.c_str());
    if (::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
      fd = s;
      return true;
    }
    ::close(s);
    if (!process_alive()) return false;
    usleep(100'000);
  }
  return false;
}

bool Mpv::Impl::write_raw(const std::string& line) {
  std::lock_guard lock(write_mutex);
  if (fd < 0) return false;
  size_t off = 0;
  while (off < line.size()) {
    ssize_t n = ::send(fd, line.data() + off, line.size() - off, MSG_NOSIGNAL);
    if (n <= 0) return false;
    off += static_cast<size_t>(n);
  }
  return true;
}

bool Mpv::Impl::read_some(std::string& into) {
  pollfd p{fd, POLLIN, 0};
  int r = ::poll(&p, 1, kPollMs);
  if (r == 0) return true;
  if (r < 0) return errno == EINTR;
  char buffer[16 * 1024];
  ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
  if (n <= 0) return false;
  into.append(buffer, static_cast<size_t>(n));
  return true;
}

void Mpv::Impl::close_ipc() {
  std::lock_guard lock(write_mutex);
  if (fd >= 0) {
    ::shutdown(fd, SHUT_RDWR);
    ::close(fd);
    fd = -1;
  }
}

void Mpv::Impl::end_process() {
  if (pid <= 0) return;
  for (int i = 0; i < 30; ++i) {
    if (waitpid(pid, nullptr, WNOHANG) != 0) {
      pid = -1;
      return;
    }
    usleep(50'000);
  }
  kill(pid, SIGKILL);
  waitpid(pid, nullptr, 0);
  pid = -1;
}

#endif

// ---- messages ----

void Mpv::Impl::send(const json& command, int request_id) {
  json message = {{"command", command}};
  if (request_id) message["request_id"] = request_id;
  std::string line = message.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
  {
    std::lock_guard lock(mutex);
    if (!problem.empty()) return;
    if (!connected) {
      waiting.push_back(std::move(line));  // sent once the pipe is open
      return;
    }
  }
  write_raw(line);
}

void Mpv::Impl::fail(const std::string& text) {
  bool was_loaded;
  {
    std::lock_guard lock(mutex);
    if (!problem.empty()) return;
    problem = text;
    connected = false;
    was_loaded = loaded;
    loaded = has_next = false;
    waiting.clear();
  }
  (void)was_loaded;
  owner->emit_lost(text);
}

void Mpv::Impl::run() {
  if (!connect_ipc()) {
    if (!stopping) fail("mpv did not open its control pipe.");
    return;
  }
  std::vector<std::string> queued;
  {
    std::lock_guard lock(mutex);
    connected = true;
    queued.swap(waiting);
  }
  // The application feeds the system's media display itself; mpv must not add its
  // own. (Older mpv has no such option; the error reply is ignored.)
  write_raw(R"({"command":["set_property","media-controls","no"]})" "\n");
  write_raw(R"({"command":["observe_property",1,"playlist-pos"]})" "\n");
  write_raw(R"({"command":["observe_property",2,"audio-device-list"]})" "\n");
  write_raw(R"({"command":["observe_property",3,"duration"]})" "\n");
  for (const auto& line : queued) write_raw(line);

  std::string buffer;
  auto last_poll = std::chrono::steady_clock::now();
  while (!stopping) {
    if (!read_some(buffer)) {
      if (!stopping) fail("mpv exited.");
      return;
    }
    for (size_t end; (end = buffer.find('\n')) != std::string::npos;) {
      std::string line = buffer.substr(0, end);
      buffer.erase(0, end + 1);
      if (!line.empty()) on_line(line);
    }
    // The position is asked for rather than observed: observing time-pos floods the
    // pipe with an event per audio frame.
    auto now = std::chrono::steady_clock::now();
    if (now - last_poll >= std::chrono::milliseconds(kPollMs)) {
      last_poll = now;
      bool ask;
      {
        std::lock_guard lock(mutex);
        ask = loaded;
      }
      if (ask) write_raw(R"({"command":["get_property","time-pos"],"request_id":1})" "\n");
    }
  }
}

void Mpv::Impl::on_line(const std::string& line) {
  json m = json::parse(line, nullptr, false);
  if (!m.is_object()) return;
  if (m.value("request_id", 0) == kTimePos) {
    if (m.contains("data") && m["data"].is_number()) {
      std::lock_guard lock(mutex);
      if (loaded) position = m["data"].get<double>();
    }
    return;
  }
  const std::string event = m.value("event", "");
  if (event.empty()) return;

  if (event == "property-change") {
    const std::string name = m.value("name", "");
    if (name == "duration") {
      std::lock_guard lock(mutex);
      // Kept after the track ends (null then), for Player to tell an early end.
      if (m.contains("data") && m["data"].is_number()) duration = m["data"].get<double>();
    } else if (name == "audio-device-list" && m.contains("data") && m["data"].is_array()) {
      std::vector<AudioDevice> list;
      for (const auto& d : m["data"]) {
        std::string id = d.value("name", "");
        if (id.empty() || id == "auto") continue;
        std::string desc = d.value("description", "");
        list.push_back({id, desc.empty() ? id : desc});
      }
      std::function<void()> changed;
      {
        std::lock_guard lock(mutex);
        devices = std::move(list);
        changed = devices_changed;
      }
      if (changed) changed();
    } else if (name == "playlist-pos") {
      // mpv went on to the second entry by itself: the gapless change. Drop the
      // played entry, so the current track is entry 0 again.
      bool advanced = false;
      {
        std::lock_guard lock(mutex);
        if (m.contains("data") && m["data"].is_number_integer() && m["data"].get<int>() == 1 && has_next) {
          has_next = false;
          position = 0;
          advanced = true;
        }
      }
      if (advanced) {
        send({"playlist-remove", 0});
        owner->emit_advanced();
      }
    }
  } else if (event == "end-file") {
    // eof: played through. error: could not be played. stop / redirect / quit: ours.
    const std::string reason = m.value("reason", "");
    bool finished = false, failed = false;
    {
      std::lock_guard lock(mutex);
      if (reason == "eof" && !has_next && loaded) {
        loaded = false;
        finished = true;
      } else if (reason == "error" && loaded) {
        loaded = has_next = false;
        failed = true;
      }
    }
    if (finished) owner->emit_finished();
    if (failed) {
      send({"stop"});
      std::string detail = m.value("file_error", "");
      owner->emit_failed(detail.empty() ? "The track could not be played." : detail);
    }
  }
}

// ---- Mpv ----

Mpv::Mpv(MpvOptions options) : impl_(std::make_unique<Impl>()) {
  impl_->owner = this;
  impl_->options = std::move(options);
  const auto& o = impl_->options;
  std::string exe = o.executable.empty() ? find_executable() : o.executable;
  std::error_code ec;
  if (exe.empty() || (exe.find_first_of("/\\") != std::string::npos && !fs::is_regular_file(exe, ec))) {
    impl_->problem = exe.empty() ? "mpv was not found." : "mpv was not found: " + exe;
    return;
  }
  const int n = ++instance_counter;
#ifdef _WIN32
  impl_->ipc_path = "\\\\.\\pipe\\eos-mpv-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(n);
#else
  std::string dir = env("XDG_RUNTIME_DIR");
  if (dir.empty()) dir = "/tmp";
  impl_->ipc_path = dir + "/eos-mpv-" + std::to_string(getpid()) + "-" + std::to_string(n) + ".sock";
  ::unlink(impl_->ipc_path.c_str());
#endif
  std::vector<std::string> args = {
      "--idle=yes",
      "--no-video",
      // Started without a console or standard handles, the Windows mpv.exe thinks it
      // was opened from Explorer and turns on its pseudo-gui profile, whose
      // force-window=yes shows an empty mpv window. Options given here come after it.
      "--force-window=no",
      "--no-terminal",
      "--no-config",
      "--load-scripts=no",
      "--audio-display=no",
      "--input-ipc-server=" + impl_->ipc_path,
      "--msg-level=all=warn",
      "--audio-client-name=" + o.client_name,
      "--demuxer-max-bytes=64MiB",
      // Gapless: open the next playlist entry ahead of time and keep the audio device
      // running across the change.
      "--gapless-audio=weak",
      "--prefetch-playlist=yes",
      // Untranscoded files carry their ReplayGain tags; mpv applies them and lowers
      // the gain where the peak would clip.
      "--replaygain=" + (o.replay_gain == "off" ? std::string("no") : o.replay_gain),
      "--replaygain-preamp=" + std::to_string(o.preamp_db),
      "--replaygain-fallback=" + std::to_string(o.fallback_db),
      "--volume=" + std::to_string(o.volume),
      std::string("--mute=") + (o.muted ? "yes" : "no"),
      "--audio-device=" + (o.audio_device.empty() ? std::string("auto") : o.audio_device),
  };
  args.insert(args.end(), o.extra_args.begin(), o.extra_args.end());
  if (!impl_->spawn(exe, args)) {
    impl_->problem = "mpv could not be started: " + exe;
    return;
  }
  impl_->reader = std::thread([this] { impl_->run(); });
}

Mpv::~Mpv() {
  if (impl_->reader.joinable()) {
    impl_->write_raw(R"({"command":["quit"]})" "\n");
    impl_->stopping = true;
    impl_->reader.join();
  }
  impl_->close_ipc();
  impl_->end_process();
#ifndef _WIN32
  if (!impl_->ipc_path.empty()) ::unlink(impl_->ipc_path.c_str());
#endif
}

bool Mpv::ok() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->problem.empty();
}

std::string Mpv::problem() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->problem;
}

namespace {

// Per-file options for a track (loadfile's last argument): they do not carry over to
// the track queued after it.
json file_options(const TrackInfo& info, double start_seconds = 0) {
  json o = json::object();
  char text[32];
  if (start_seconds > 0.5) {
    std::snprintf(text, sizeof(text), "%.2f", start_seconds);
    o["start"] = text;
  }
  if (info.tagless) {
    // No tags to read: mpv applies the fallback gain whenever its ReplayGain is off.
    std::snprintf(text, sizeof(text), "%.2f", std::clamp(info.gain_db, -100.0, 30.0));
    o["replaygain"] = "no";
    o["replaygain-fallback"] = text;
  }
  return o;
}

}  // namespace

void Mpv::play(const std::string& url, double start_seconds, bool paused, const TrackInfo& info) {
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->problem.empty()) return;
    impl_->loaded = true;
    impl_->has_next = false;
    impl_->position = start_seconds;
    impl_->duration = 0;
  }
  impl_->send({"set_property", "pause", paused});
  const json options = file_options(info, start_seconds);
  if (!options.empty())
    impl_->send({"loadfile", url, "replace", -1, options});
  else
    impl_->send({"loadfile", url, "replace"});
}

void Mpv::set_next(const std::string& url, const TrackInfo& info) {
  bool had;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->problem.empty() || !impl_->loaded) return;
    had = impl_->has_next;
    impl_->has_next = !url.empty();
  }
  if (had) impl_->send({"playlist-remove", 1});
  if (url.empty()) return;
  const json options = file_options(info);
  if (!options.empty())
    impl_->send({"loadfile", url, "append", -1, options});
  else
    impl_->send({"loadfile", url, "append"});
}

void Mpv::set_paused(bool paused) { impl_->send({"set_property", "pause", paused}); }

void Mpv::seek(double seconds) {
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->loaded) return;
    impl_->position = seconds;
  }
  impl_->send({"seek", seconds, "absolute"});
}

void Mpv::stop() {
  {
    std::lock_guard lock(impl_->mutex);
    impl_->loaded = impl_->has_next = false;
    impl_->position = impl_->duration = 0;
  }
  impl_->send({"stop"});
}

void Mpv::set_volume(int percent) { impl_->send({"set_property", "volume", std::clamp(percent, 0, 100)}); }
void Mpv::set_muted(bool muted) { impl_->send({"set_property", "mute", muted}); }

// Both stay as they were when a track ends, until the next play() or stop().
double Mpv::position() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->position;
}

double Mpv::duration() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->duration;
}

void Mpv::set_replay_gain(const std::string& mode, double preamp_db, double fallback_db) {
  impl_->send({"set_property", "replaygain", mode == "off" ? std::string("no") : mode});
  impl_->send({"set_property", "replaygain-preamp", preamp_db});
  impl_->send({"set_property", "replaygain-fallback", fallback_db});
}

void Mpv::set_audio_device(const std::string& id) {
  impl_->send({"set_property", "audio-device", id.empty() ? std::string("auto") : id});
}

std::vector<AudioDevice> Mpv::audio_devices() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->devices;
}

void Mpv::on_audio_devices_changed(std::function<void()> f) {
  std::lock_guard lock(impl_->mutex);
  impl_->devices_changed = std::move(f);
}

}  // namespace eos::client
