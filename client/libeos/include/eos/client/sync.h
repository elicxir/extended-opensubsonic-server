// SyncClient: the shared remote control (/ext/session, docs/sync.md).
//
// The server keeps one queue and playback state per user; every device that is
// connected with the same account sees the same thing. One device, the "active" one,
// makes the sound; the others show it and send commands. SyncClient keeps a copy of
// that state, follows the server's changes, and sends edits and commands.
//
//   SyncClient sync({.base_url = "http://nas:4540", .api_key = key, .client_name = "kleulir"},
//                   {.device_id = id, .device_name = "Desktop"});
//   sync.on_change = [&](const SyncState& s, unsigned what) { ... };  // its own thread
//   sync.start();
//   sync.replace({song1, song2});
//   sync.play();
//
// - It runs on a thread of its own: it connects, says hello, reads the server's
//   messages and connects again (after 1, 2, 4 ... at most 30 seconds) when the
//   connection is lost. on_change and on_error are called on that thread; hand the
//   work to your UI thread from there. Do not call stop() or destroy the SyncClient
//   from inside a callback.
// - The server's state is the truth. An edit or a command is only sent; the result
//   comes back in on_change, for every device alike. Nothing is applied locally first.
// - Sending does not wait for the server's answer. It returns false when not
//   connected; nothing is kept to be sent later (on reconnecting, the server's state
//   is the one to follow).
// - The device id must stay the same for a device across runs, and belongs to one
//   user (the server refuses it for another).
// - Needs a libcurl with WebSocket support (ws, wss). Without it, status() stays
//   SyncStatus::unsupported.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "eos/client/api.h"

namespace eos::client {

struct QueueEntry {
  std::string entry_id;  // given by the server; tells duplicates apart
  std::string track_id;  // a song id (Api::song(), Api::ext_song())
  bool operator==(const QueueEntry&) const = default;
};

struct SyncDevice {
  std::string id, name, client;
  bool connected = false;
  bool active = false;  // the device that makes the sound
  int volume = 100;     // 0..100, this device's own
  bool muted = false;
};

struct SyncState {
  std::vector<QueueEntry> queue;
  int64_t revision = 0;  // goes up by one with every change to the queue
  std::optional<std::string> current_entry_id;
  int64_t position_ms = 0;  // where the current entry was at `at`
  bool playing = false;
  std::optional<std::string> active_device_id;
  // The active device's volume and mute; empty while there is no active device.
  std::optional<int> volume;
  std::optional<bool> muted;
  // off, all, one: the user's, not the active device's. Empty from a server that
  // keeps none (older than eos 1.3).
  std::optional<std::string> repeat;
  // Goes up each time the server itself changes where playback is (a command, an
  // edit that moves the current entry). Progress carries the last one heard of.
  int64_t seq = 0;
  int64_t at = 0;  // server time (UNIX ms) when position_ms was true
  std::vector<SyncDevice> devices;

  // The current entry's place in the queue.
  std::optional<size_t> current_index() const;
  const QueueEntry* current() const;
  // The position at a server time: moves on from position_ms while playing.
  int64_t position_at(int64_t server_time_ms) const;
};

// What on_change reports as changed (bits).
enum SyncChange : unsigned {
  sync_queue = 1,       // the queue (a `state` message; playback comes with it)
  sync_playback = 2,    // current entry, position, playing, active device, volume, repeat
  sync_devices = 4,     // the device list
  sync_connection = 8,  // status()
};

enum class SyncStatus {
  stopped,       // before start() and after stop()
  connecting,    // connecting, or waiting to try again
  connected,     // hello answered: the state is the server's
  unauthorized,  // the key was refused; it does not try again
  unsupported,   // libcurl has no WebSocket support
};

struct SyncDeviceInfo {
  std::string device_id;    // 1..128 characters, fixed per device
  std::string device_name;  // shown to the other devices; empty: the id
};

// One change in a queue.edit message (docs/sync.md). Build with the functions below.
struct QueueOp {
  std::string op;  // replace, insert, remove, move, clear
  std::vector<std::string> tracks;      // replace, insert
  std::vector<std::string> entry_ids;   // remove; move uses the first
  std::optional<std::string> after_entry_id;  // insert
  std::optional<int> index;             // insert (at), replace (current), move (to)
  std::optional<int64_t> position_ms;   // replace

  // A new queue; `current_index` is the entry to play.
  static QueueOp replace(std::vector<std::string> track_ids, int current_index = 0, int64_t position_ms = 0);
  // After an entry (dropped by the server when that entry is gone), or at the end.
  static QueueOp insert_after(std::vector<std::string> track_ids, std::string entry_id);
  static QueueOp insert_at(std::vector<std::string> track_ids, int index);
  static QueueOp append(std::vector<std::string> track_ids);
  static QueueOp remove(std::vector<std::string> entry_ids);
  static QueueOp move(std::string entry_id, int to_index);
  static QueueOp clear();
};

// What the active device reports (docs/sync.md: every 10 s, and on a change of track,
// a seek, pause or resume, and a volume change made on the device itself).
struct Progress {
  std::optional<std::string> entry_id;  // the entry it is playing
  int64_t position_ms = 0;
  bool playing = false;
  std::optional<int> volume;
  std::optional<bool> muted;
  // SyncState::seq as this device last heard it: a report made before the server's
  // latest change is not taken for where playback is.
  std::optional<int64_t> seq;
};

class SyncClient {
 public:
  // `server` needs base_url and api_key (a Subsonic token session cannot connect).
  SyncClient(Options server, SyncDeviceInfo device);
  ~SyncClient();  // stops
  SyncClient(const SyncClient&) = delete;
  SyncClient& operator=(const SyncClient&) = delete;

  // Set before start(). `what` is a mix of SyncChange bits.
  std::function<void(const SyncState& state, unsigned what)> on_change;
  // An `error` message from the server (a refused edit or command).
  std::function<void(const std::string& message)> on_error;

  void start();
  void stop();  // closes the connection and waits for the thread

  SyncStatus status() const;
  SyncState state() const;  // a copy
  const std::string& device_id() const;
  // This device makes the sound.
  bool is_active() const;
  // Another device of the same user is connected too.
  bool is_shared() const;
  // The server's clock as seen here (estimated from its messages), UNIX ms.
  int64_t server_time() const;
  // The current position now, moved on while playing.
  int64_t position_now() const;

  // ---- queue.edit ----
  bool edit(const std::vector<QueueOp>& ops);  // applied in this order, as one revision
  bool replace(std::vector<std::string> track_ids, int current_index = 0, int64_t position_ms = 0);
  bool append(std::vector<std::string> track_ids);
  bool insert_after(std::vector<std::string> track_ids, std::string entry_id);
  bool remove(std::vector<std::string> entry_ids);
  bool move(std::string entry_id, int to_index);
  bool clear();

  // ---- control ----
  bool play();
  bool pause();
  bool seek(int64_t position_ms);
  bool jump(const std::string& entry_id);  // from its start
  bool next();
  bool previous();  // past 3 s: the same entry from its start
  bool set_volume(int volume);                       // the active device's, 0..100
  bool set_muted(std::optional<bool> muted = std::nullopt);  // empty: toggles
  bool set_repeat(const std::string& mode);                  // off, all, one

  // ---- the active device ----
  bool progress(const Progress& p);
  // Makes another (connected) device the active one, or this one.
  bool transfer(const std::string& target_device_id);
  // Takes a device that is not connected (and not the active one) off the list.
  bool forget(const std::string& device_id);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// "http://host:4540/x" -> "ws://host:4540/x/ext/session" (https -> wss).
std::string session_url(const std::string& base_url);

}  // namespace eos::client
