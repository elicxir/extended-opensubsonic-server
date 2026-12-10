// Player: one device's side of the shared remote control. It owns a SyncClient and
// plays through an Output when this device is the active one (the one that makes the
// sound); otherwise it is a remote control for the device that is.
//
//   auto api = std::make_shared<Api>(server);
//   Mpv mpv({.client_name = "kleulir"});
//   Player player(api, {.device_id = id, .device_name = "Desktop"}, mpv);
//   player.on_change = [&](const PlayerState& s, unsigned what) { ... };  // its own thread
//   player.start();
//   player.play_tracks({song1, song2}, 0);
//
// The active device acts first and tells the server afterwards: play, pause, seek,
// next and the rest reach the output at once and are reported with `progress`, so
// they do not wait for the server (or for it to be reachable). What comes back from
// the server is followed only where it differs from what the device is doing (another
// track, playing or not, a position more than 2 s away), and not while the device's
// own reports are still on their way. Without a connection the active device goes on
// with the queue it has; when it is back, its position is the one the server takes.
//
// On a device that is not active, the same calls are sent to the server as commands,
// and the active device carries them out. Pressing play where no device is active,
// or where the active one is not connected, makes this device the active one.
//
// Repeat is the user's, shared like the queue: set_repeat() on any device sends it to
// the server, and every device follows what the server says (the active device plays
// by it). It shows at once where it was set. With a server that keeps none, it is
// this device's own. Shuffle is not a mode: shuffle the tracks before play_tracks()
// or append().
//
// Local mode (PlayerOptions::local, and always for a session without an API key,
// i.e. a plain OpenSubsonic server): no SyncClient; the queue is kept here, by the
// same rules as the server's, and this device is always the one that plays.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "eos/client/api.h"
#include "eos/client/output.h"
#include "eos/client/sync.h"

namespace eos::client {

// A play not yet reported to the server (Api::scrobble). Kept by the application
// between runs, so a play made while offline is counted once the server is back.
struct PlayRecord {
  std::string track_id;
  int64_t time_ms = 0;  // when it was played (UNIX ms)
  bool operator==(const PlayRecord&) const = default;
};

struct PlayerOptions {
  // Each queue entry's URL; default: Api::stream_url(track_id).
  std::function<std::string(const std::string& track_id)> stream_url;
  // What the output is told about a track; default: just the id. Called on the
  // player's thread, so keep it quick (a cache, not a request).
  std::function<TrackInfo(const std::string& track_id)> track_info;
  // Plays from an earlier run still to be sent, and where to keep them when they
  // change (called on the player's thread).
  std::vector<PlayRecord> pending_plays;
  std::function<void(const std::vector<PlayRecord>&)> save_plays;
  bool count_plays = true;  // false: nothing is scrobbled (test and demo runs)
  int progress_interval_ms = 10'000;
  int max_failures = 3;  // tracks in a row that would not play before it stops

  // Local mode: the queue is not shared. Where it starts (from an earlier run; loaded,
  // not played) and where to keep it when it changes (on the player's thread).
  bool local = false;
  std::optional<SyncState> local_queue;
  std::function<void(const SyncState&)> save_local_queue;
};

struct PlayerState {
  SyncState shared;       // the queue and the server's view of playback
  SyncStatus connection = SyncStatus::stopped;
  bool local = false;     // local mode: nothing is shared
  bool active = false;    // this device makes the sound
  bool shared_with_others = false;  // another device of the user is connected
  // What is playing, as this device sees it: its own when active, else the server's.
  std::optional<std::string> current_entry_id;
  std::string current_track_id;
  bool playing = false;
  int volume = 100;
  bool muted = false;
  std::string repeat = "off";  // off, all, one
  // Waiting: the server cannot be reached, or the output is gone. Goes on by itself.
  bool stalled = false;
};

enum PlayerChange : unsigned {
  player_queue = 1,
  player_playback = 2,  // current track, playing, active device, volume, repeat
  player_devices = 4,
  player_connection = 8,
};

class Player {
 public:
  // `output` must outlive the Player. The SyncClient inside is made from api's Options.
  Player(std::shared_ptr<Api> api, SyncDeviceInfo device, Output& output, PlayerOptions options = {});
  ~Player();  // stops; leaves the output stopped
  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;

  // Set before start(). Called on the player's thread; `what`: PlayerChange bits.
  std::function<void(const PlayerState& state, unsigned what)> on_change;
  std::function<void(const std::string& message)> on_error;  // the server refused something

  void start();  // connects
  void stop();

  PlayerState state() const;
  // Where the current track is now, in ms (the output's when active).
  int64_t position_ms() const;

  // Null in local mode.
  SyncClient* sync();

  // ---- queue edits (to the server, or to the local queue) ----
  void append(std::vector<std::string> track_ids);
  void play_next(std::vector<std::string> track_ids);  // after the current entry
  void insert_at(std::vector<std::string> track_ids, int index);
  void remove(std::vector<std::string> entry_ids);
  void move(const std::string& entry_id, int to_index);
  void clear();

  // ---- transport: local when active, sent to the server otherwise ----
  // A new queue, played from `index` at once.
  void play_tracks(std::vector<std::string> track_ids, int index = 0);
  void play();
  void pause();
  void toggle();
  void next();
  void previous();  // past 3 s: the same track from its start
  void seek(int64_t position_ms);
  void jump(const std::string& entry_id);  // and play
  void set_volume(int volume);
  void set_muted(bool muted);
  void set_repeat(const std::string& mode);  // off, all, one
  // Makes this device the one that plays.
  void play_here();
  // Swaps the output (mpv went away, say); a loaded track goes on where it was.
  void set_output(Output& output);

 private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

}  // namespace eos::client
