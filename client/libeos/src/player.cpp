// Player: everything that changes its state runs on one Worker thread: the
// SyncClient's messages, the output's events, the application's calls and the
// timers. Requests to the server that wait for an answer (ping, scrobble) run on
// short-lived threads of their own and post their result back.
#include "eos/client/player.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include <thread>

#include "worker.h"

namespace eos::client {

namespace {

int64_t now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

// A report of ours whose echo from the server has not come back yet; older ones are
// taken as lost (the server drops progress from a device that is not active).
constexpr int64_t kEchoWaitMs = 3000;
// The position the server says and the one playing here may differ this much
// before the output is moved.
constexpr double kDriftSeconds = 2.0;
constexpr int kMaxRetryMs = 30'000;
constexpr size_t kMaxPlays = 5000;

}  // namespace

struct Player::Impl {
  Player* owner = nullptr;
  std::shared_ptr<Api> api;
  SyncDeviceInfo device;
  PlayerOptions opt;
  std::atomic<Output*> output{nullptr};
  std::unique_ptr<SyncClient> sync;  // null in local mode
  bool local = false;
  uint64_t local_ids = 0;
  std::shared_ptr<Worker> worker = std::make_shared<Worker>();

  // ---- worker thread only ----
  SyncState server;
  SyncStatus status = SyncStatus::stopped;
  bool active = false;  // acting as the device that plays
  std::optional<std::string> entry;  // the entry playing here
  std::string track;
  // play_tracks(): the track started before the server has given it an entry.
  std::optional<std::string> provisional;
  int64_t provisional_revision = 0;
  int64_t provisional_since = 0;
  bool loaded = false;   // the output has the track
  bool playing = false;  // meant to be playing
  double position = 0;   // seconds, while not loaded
  std::optional<std::string> next_entry;  // what the output goes on with
  std::string next_track;
  bool next_set = false;
  int volume = 100;
  bool muted = false;
  std::string repeat = "off";
  // set_repeat(): the mode sent to the server, until it comes back (or is taken as lost).
  std::optional<std::string> repeat_sent;
  int64_t repeat_sent_at = 0;
  int failures = 0;
  double retried_at = -1;
  bool stalled = false;
  bool resume_wanted = false;
  int retry_ms = 1000;
  uint64_t retry_timer = 0, progress_timer = 0;
  struct Sent {
    int64_t position_ms;
    bool playing;
    int64_t at;
    int64_t seq;  // the server's seq it was sent with
  };
  std::deque<Sent> pending;  // our progress reports, oldest first
  std::vector<PlayRecord> plays;
  bool sending_plays = false;

  // ---- published (any thread) ----
  mutable std::mutex pub_mutex;
  PlayerState pub;
  bool pub_loaded = false;
  int64_t pub_position_ms = 0;

  // helpers
  Output& out() { return *output.load(); }
  double local_position() { return loaded ? out().position() : position; }
  std::optional<size_t> index_of(const std::optional<std::string>& id) const {
    if (!id) return std::nullopt;
    for (size_t i = 0; i < server.queue.size(); ++i)
      if (server.queue[i].entry_id == *id) return i;
    return std::nullopt;
  }
  bool active_device_connected() const {
    if (!server.active_device_id) return false;
    for (const auto& d : server.devices)
      if (d.id == *server.active_device_id) return d.connected;
    return false;
  }
  bool should_take_over() const {
    return !active && status == SyncStatus::connected && (!server.active_device_id || !active_device_connected());
  }
  std::string url_of(const std::string& t) { return opt.stream_url ? opt.stream_url(t) : api->stream_url(t); }
  TrackInfo info_of(const std::string& t) {
    if (opt.track_info) return opt.track_info(t);
    TrackInfo i;
    i.track_id = t;
    return i;
  }

  void post(std::function<void()> f) { worker->post(std::move(f)); }
  int64_t server_time() const { return sync ? sync->server_time() : now_ms(); }

  // The queue: edits go to the server, or are applied here in local mode.
  void edit(std::vector<QueueOp> ops);
  void apply_local(const std::vector<QueueOp>& ops);
  void save_local();

  // playback
  void load(const std::optional<std::string>& e, const std::string& t, double at, bool play);
  void unload();
  void update_next();
  void report();
  void schedule_progress();
  void go(const QueueEntry& e);
  void step_next();
  void end_of_queue();
  void take_over(bool play);
  void gain_active();
  void lose_active();
  void follow();
  void follow_repeat();

  // events
  void on_sync(const SyncState& s, unsigned what);
  void reconcile(unsigned what);
  void on_advanced(Output* from);
  void on_finished(Output* from);
  void on_failed(Output* from, const std::string& reason);
  void on_lost(Output* from, const std::string& reason);
  void hold();
  void retry_later();
  void count_play(const std::string& t);
  void send_plays();
  void attach(Output& o);

  void publish(unsigned changes);
};

// ---- playback ----

void Player::Impl::load(const std::optional<std::string>& e, const std::string& t, double at, bool play) {
  entry = e;
  track = t;
  if (t.empty()) {
    unload();
    return;
  }
  out().play(url_of(t), at, !play, info_of(t));
  loaded = true;
  playing = play;
  position = at;
  next_set = false;
  next_entry.reset();
  stalled = false;
  resume_wanted = false;
  update_next();
  schedule_progress();
}

void Player::Impl::unload() {
  if (loaded) out().stop();
  loaded = false;
  playing = false;
  next_set = false;
  next_entry.reset();
  schedule_progress();
}

// Keeps the output's "next" in step with the queue, for the gapless change. Repeat
// one is not handed to it: the track is started again when it ends.
void Player::Impl::update_next() {
  if (!active || !loaded) return;
  std::optional<QueueEntry> following;
  if (auto i = index_of(entry); i && repeat != "one") {
    if (*i + 1 < server.queue.size())
      following = server.queue[*i + 1];
    else if (repeat == "all" && !server.queue.empty())
      following = server.queue.front();
  }
  std::optional<std::string> id = following ? std::optional(following->entry_id) : std::nullopt;
  if (next_set && id == next_entry) return;
  next_set = true;
  next_entry = id;
  next_track = following ? following->track_id : std::string();
  out().set_next(following ? url_of(following->track_id) : std::string(), following ? info_of(following->track_id)
                                                                                     : TrackInfo{});
}

void Player::Impl::report() {
  if (local) {
    // The local queue's playback is this device's.
    server.current_entry_id = entry;
    server.position_ms = static_cast<int64_t>(std::llround(local_position() * 1000));
    server.playing = playing;
    server.at = now_ms();
    server.volume = volume;
    server.muted = muted;
    server.repeat = repeat;
    save_local();
    return;
  }
  if (!active || !entry) return;
  Progress p;
  p.entry_id = entry;
  p.position_ms = static_cast<int64_t>(std::llround(local_position() * 1000));
  p.playing = playing;
  p.volume = volume;
  p.muted = muted;
  p.seq = server.seq;
  if (sync->progress(p)) pending.push_back({p.position_ms, p.playing, now_ms(), server.seq});
}

void Player::Impl::schedule_progress() {
  if (progress_timer) worker->cancel(progress_timer);
  progress_timer = 0;
  if (!active || !playing) return;
  progress_timer = worker->post_after(opt.progress_interval_ms, [this] {
    progress_timer = 0;
    report();
    schedule_progress();
  });
}

void Player::Impl::go(const QueueEntry& e) {
  retried_at = -1;
  load(e.entry_id, e.track_id, 0, true);
  report();
}

void Player::Impl::step_next() {
  auto i = index_of(entry);
  const size_t n = server.queue.size();
  if (i && *i + 1 < n)
    go(server.queue[*i + 1]);
  else if (repeat == "all" && n > 0)
    go(server.queue.front());
  else
    end_of_queue();
}

// Past the last entry: stopped at the start of the current one, as the server does.
void Player::Impl::end_of_queue() {
  unload();
  position = 0;
  report();
}

// This device starts playing for everyone: the active device is gone or there is none.
void Player::Impl::take_over(bool play) {
  active = true;
  pending.clear();
  if (sync && server.active_device_id && *server.active_device_id != device.device_id)
    sync->transfer(device.device_id);
  const QueueEntry* c = server.current();
  if (!c && !server.queue.empty()) c = &server.queue.front();
  if (!c) {
    playing = false;
    return;
  }
  // The position the last device reported (not moved on: it is not playing any more).
  double at = c->entry_id == server.current_entry_id ? server.position_ms / 1000.0 : 0;
  if (play)
    load(c->entry_id, c->track_id, at, true);
  else {
    entry = c->entry_id;
    track = c->track_id;
    position = at;
  }
  report();
}

// The server made this device the active one (a transfer from elsewhere).
void Player::Impl::gain_active() {
  active = true;
  pending.clear();
  failures = 0;
  entry.reset();
  track.clear();
  follow();
  report();
}

void Player::Impl::lose_active() {
  active = false;
  pending.clear();
  provisional.reset();
  unload();
  stalled = false;
  resume_wanted = false;
  if (retry_timer) worker->cancel(retry_timer);
  retry_timer = 0;
}

// Plays what the server says, changing only what differs.
void Player::Impl::follow() {
  const QueueEntry* target = server.current();
  if (!target) {
    unload();
    entry.reset();
    track.clear();
    position = 0;
    return;
  }
  const double at = server.position_at(server_time()) / 1000.0;
  if (entry != target->entry_id) {
    retried_at = -1;
    if (server.playing) {
      load(target->entry_id, target->track_id, at, true);
    } else {
      unload();
      entry = target->entry_id;
      track = target->track_id;
      position = at;
    }
  } else {
    if (server.playing && !playing) {
      if (loaded) {
        out().set_paused(false);
        playing = true;
      } else {
        load(entry, track, at, true);
      }
    } else if (!server.playing && playing) {
      if (loaded) out().set_paused(true);
      playing = false;
    }
    if (loaded && std::abs(out().position() - at) > kDriftSeconds)
      out().seek(at);
    else if (!loaded)
      position = at;
  }
  if (server.volume && *server.volume != volume) {
    volume = *server.volume;
    out().set_volume(volume);
  }
  if (server.muted && *server.muted != muted) {
    muted = *server.muted;
    out().set_muted(muted);
  }
  schedule_progress();
}

// The server's repeat, unless ours is still on its way.
void Player::Impl::follow_repeat() {
  if (!server.repeat) return;  // a server that keeps none: this device's own
  if (repeat_sent) {
    if (*server.repeat != *repeat_sent && now_ms() - repeat_sent_at < kEchoWaitMs) return;
    repeat_sent.reset();
  }
  if (*server.repeat == repeat) return;
  repeat = *server.repeat;
  next_set = false;
  update_next();
}

// ---- events from the server ----

void Player::Impl::on_sync(const SyncState& s, unsigned what) {
  server = s;
  const SyncStatus was = status;
  status = sync->status();
  if ((what & sync_connection) && status == SyncStatus::connected && was != SyncStatus::connected) {
    // Back. Still the active device: where it went on playing is the new position.
    if (active) {
      if (server.active_device_id == device.device_id) {
        pending.clear();
        report();
      } else {
        lose_active();
      }
    }
    send_plays();
  }
  // play_tracks(): the entry for the track that is already playing.
  if (provisional && server.revision > provisional_revision) {
    const QueueEntry* c = server.current();
    if (c && c->track_id == *provisional) {
      entry = c->entry_id;
      provisional.reset();
      next_set = false;
      update_next();
      report();
    } else if (now_ms() - provisional_since > 5000) {
      provisional.reset();  // the server never took it; follow what it says
    }
  }
  if (status == SyncStatus::connected && !provisional) reconcile(what);
  if (what & (sync_playback | sync_queue)) follow_repeat();
  if (active && (what & sync_queue)) update_next();
  unsigned changes = 0;
  if (what & sync_queue) changes |= player_queue | player_playback;
  if (what & sync_playback) changes |= player_playback;
  if (what & sync_devices) changes |= player_devices;
  if (what & sync_connection) changes |= player_connection;
  publish(changes);
}

void Player::Impl::reconcile(unsigned what) {
  const int64_t now = now_ms();
  // Reports older than a change the server made (a remote control's command) do not
  // come back as they were sent: the server's state is what to follow now.
  while (!pending.empty() && (now - pending.front().at > kEchoWaitMs || pending.front().seq < server.seq))
    pending.pop_front();
  const bool server_says_active = server.active_device_id == device.device_id;
  if (!server_says_active) {
    // Another device plays now. (Not while our own take-over is still on its way:
    // what the server sent before it names the device it replaces.)
    if (active && server.active_device_id && pending.empty()) lose_active();
    return;
  }
  if (!active) {
    gain_active();
    return;
  }
  if (!(what & (sync_playback | sync_queue))) return;
  if (!pending.empty()) {
    // Our own report coming back; what came before it is already overtaken by it.
    const Sent& f = pending.front();
    if (server.playing == f.playing && server.position_ms == f.position_ms) pending.pop_front();
    if (!pending.empty()) return;
    // The last echo: the server now holds what this device does, unless something
    // else changed meanwhile (the entry playing here was removed, say).
  }
  follow();
}

// ---- events from the output ----

void Player::Impl::on_advanced(Output* from) {
  if (from != output.load() || !active || !next_entry) return;
  count_play(track);
  entry = next_entry;
  track = next_track;
  next_set = false;
  next_entry.reset();
  failures = 0;
  retried_at = -1;
  update_next();
  report();
  schedule_progress();
  publish(player_playback);
}

void Player::Impl::on_finished(Output* from) {
  if (from != output.load() || !active || !loaded) return;
  const double at = out().position(), length = out().duration();
  // Ended well before its end: the stream broke off. Go on from there (once per
  // place; a second early end there is taken as the end).
  if (length > 0 && at < length - 5 && std::abs(at - retried_at) > 1) {
    retried_at = at;
    load(entry, track, at, true);
    return;
  }
  count_play(track);
  loaded = false;
  if (repeat == "one") {
    load(entry, track, 0, true);
    report();
  } else {
    // A following entry would have been handed over (advanced); there is none.
    end_of_queue();
  }
  publish(player_playback);
}

void Player::Impl::on_failed(Output* from, const std::string&) {
  if (from != output.load() || !active) return;
  loaded = false;
  position = 0;
  // The track's fault, or the way to it? Only the first is a reason to skip it.
  auto self = owner->impl_;
  std::thread([self] {
    bool reachable = true;
    try {
      self->api->ping();
    } catch (const Error& e) {
      reachable = !e.offline();
    } catch (const std::exception&) {
    }
    self->post([self, reachable] {
      if (!self->active) return;
      if (!reachable) {
        self->hold();
        return;
      }
      if (++self->failures >= self->opt.max_failures) {
        self->failures = 0;
        self->end_of_queue();  // not through the whole queue (or round and round)
      } else {
        self->step_next();
      }
      self->publish(player_playback);
    });
  }).detach();
}

void Player::Impl::on_lost(Output* from, const std::string&) {
  if (from != output.load()) return;
  // Not the track's fault: keep the place and wait for set_output().
  if (loaded) position = out().position();
  resume_wanted = resume_wanted || playing;
  loaded = false;
  playing = false;
  stalled = true;
  schedule_progress();
  publish(player_playback);
}

// The server cannot be reached: wait at this place, and go on when it can.
void Player::Impl::hold() {
  resume_wanted = true;
  playing = false;
  stalled = true;
  schedule_progress();
  retry_later();
  publish(player_playback);
}

void Player::Impl::retry_later() {
  if (retry_timer) worker->cancel(retry_timer);
  retry_timer = worker->post_after(retry_ms, [this] {
    retry_timer = 0;
    auto self = owner->impl_;
    std::thread([self] {
      bool reachable = true;
      try {
        self->api->ping();
      } catch (const Error& e) {
        reachable = !e.offline();
      } catch (const std::exception&) {
      }
      self->post([self, reachable] {
        if (!self->stalled) return;
        if (!reachable) {
          self->retry_ms = std::min(self->retry_ms * 2, kMaxRetryMs);
          self->retry_later();
          return;
        }
        self->retry_ms = 1000;
        self->send_plays();
        if (self->active && self->resume_wanted && !self->track.empty()) {
          self->load(self->entry, self->track, self->position, true);
          self->report();
        }
        self->stalled = false;
        self->publish(player_playback);
      });
    }).detach();
  });
}

// The playing device counts the play (docs/sync.md). Kept until the server has it.
void Player::Impl::count_play(const std::string& t) {
  if (t.empty() || !opt.count_plays) return;
  plays.push_back({t, now_ms()});
  if (plays.size() > kMaxPlays) plays.erase(plays.begin());
  if (opt.save_plays) opt.save_plays(plays);
  send_plays();
}

void Player::Impl::send_plays() {
  if (sending_plays || plays.empty()) return;
  sending_plays = true;
  auto self = owner->impl_;
  std::thread([self, batch = plays] {
    size_t sent = 0;
    for (const auto& p : batch) {
      try {
        self->api->scrobble(p.track_id, p.time_ms);
      } catch (const Error& e) {
        if (e.offline()) break;  // keep it, and what follows, for later
        // Refused (the track is gone, say): asking again would not help.
      } catch (const std::exception&) {
        break;
      }
      ++sent;
    }
    self->post([self, sent] {
      self->sending_plays = false;
      self->plays.erase(self->plays.begin(),
                        self->plays.begin() + static_cast<long>(std::min(sent, self->plays.size())));
      if (sent > 0 && self->opt.save_plays) self->opt.save_plays(self->plays);
      if (sent > 0) self->send_plays();  // plays counted while these were on their way
    });
  }).detach();
}

void Player::Impl::attach(Output& o) {
  std::weak_ptr<Worker> w = worker;
  Output* p = &o;
  auto post = [w](std::function<void()> f) {
    if (auto worker = w.lock()) worker->post(std::move(f));
  };
  o.set_events({
      .advanced = [this, post, p] { post([this, p] { on_advanced(p); }); },
      .finished = [this, post, p] { post([this, p] { on_finished(p); }); },
      .failed = [this, post, p](const std::string& r) { post([this, p, r] { on_failed(p, r); }); },
      .lost = [this, post, p](const std::string& r) { post([this, p, r] { on_lost(p, r); }); },
  });
}

// ---- the queue ----

void Player::Impl::edit(std::vector<QueueOp> ops) {
  if (!local) {
    sync->edit(ops);
    return;
  }
  report();  // the local queue's playback as it is now
  apply_local(ops);
  follow();  // the entry playing may have gone
  update_next();
  report();
  publish(player_queue | player_playback);
}

// The server's rules (docs/sync.md), for the queue kept here.
void Player::Impl::apply_local(const std::vector<QueueOp>& ops) {
  auto make = [this](const std::vector<std::string>& tracks) {
    std::vector<QueueEntry> v;
    for (const auto& t : tracks) v.push_back({"local-" + std::to_string(++local_ids), t});
    return v;
  };
  auto& q = server.queue;
  bool changed = false;
  for (const auto& op : ops) {
    if (op.op == "replace") {
      q = make(op.tracks);
      const int i = op.index.value_or(0);
      if (q.empty())
        server.current_entry_id.reset();
      else
        server.current_entry_id = q[i >= 0 && i < static_cast<int>(q.size()) ? i : 0].entry_id;
      server.position_ms = op.position_ms.value_or(0);
      changed = true;
    } else if (op.op == "insert") {
      auto added = make(op.tracks);
      if (added.empty()) continue;
      size_t at = q.size();
      if (op.after_entry_id) {
        auto i = index_of(op.after_entry_id);
        if (!i) continue;
        at = *i + 1;
      } else if (op.index) {
        at = static_cast<size_t>(std::clamp(*op.index, 0, static_cast<int>(q.size())));
      }
      q.insert(q.begin() + static_cast<long>(at), added.begin(), added.end());
      if (!server.current_entry_id) {
        server.current_entry_id = added.front().entry_id;
        server.position_ms = 0;
      }
      changed = true;
    } else if (op.op == "remove") {
      auto gone = [&](const QueueEntry& e) {
        return std::find(op.entry_ids.begin(), op.entry_ids.end(), e.entry_id) != op.entry_ids.end();
      };
      auto current = index_of(server.current_entry_id);
      const bool current_gone = current && gone(q[*current]);
      size_t before_current = 0;
      for (size_t i = 0; current && i < *current; ++i) before_current += gone(q[i]) ? 1 : 0;
      const size_t size = q.size();
      std::erase_if(q, gone);
      if (q.size() == size) continue;
      if (current_gone) {
        // The next entry (now in the same place) becomes current.
        const size_t at = *current - before_current;
        if (q.empty()) {
          server.current_entry_id.reset();
          server.playing = false;
        } else if (at >= q.size()) {
          // It was the last: the end of the queue, stopped at the start of the new last.
          server.current_entry_id = q.back().entry_id;
          server.playing = false;
        } else {
          server.current_entry_id = q[at].entry_id;
        }
        server.position_ms = 0;
      }
      changed = true;
    } else if (op.op == "move") {
      auto i = op.entry_ids.empty() ? std::nullopt : index_of(op.entry_ids.front());
      if (!i) continue;
      QueueEntry e = q[*i];
      q.erase(q.begin() + static_cast<long>(*i));
      q.insert(q.begin() + std::clamp<long>(op.index.value_or(0), 0, static_cast<long>(q.size())), e);
      changed = true;
    } else if (op.op == "clear") {
      q.clear();
      server.current_entry_id.reset();
      server.playing = false;
      server.position_ms = 0;
      changed = true;
    }
  }
  if (!changed) return;
  ++server.revision;
  server.at = now_ms();
}

void Player::Impl::save_local() {
  if (local && opt.save_local_queue) opt.save_local_queue(server);
}

void Player::Impl::publish(unsigned changes) {
  PlayerState s;
  s.shared = server;
  s.connection = status;
  s.local = local;
  s.active = active;
  for (const auto& d : server.devices)
    if (d.connected && d.id != device.device_id) s.shared_with_others = true;
  if (active) {
    s.current_entry_id = entry;
    s.current_track_id = track;
    s.playing = playing;
    s.volume = volume;
    s.muted = muted;
  } else {
    s.current_entry_id = server.current_entry_id;
    if (const QueueEntry* c = server.current()) s.current_track_id = c->track_id;
    s.playing = server.playing;
    s.volume = server.volume.value_or(volume);
    s.muted = server.muted.value_or(muted);
  }
  s.repeat = repeat;
  s.stalled = stalled;
  {
    std::lock_guard lock(pub_mutex);
    pub = s;
    pub_loaded = loaded;
    pub_position_ms = static_cast<int64_t>(std::llround(position * 1000));
  }
  if (changes && owner->on_change) owner->on_change(s, changes);
}

// ---- Player ----

Player::Player(std::shared_ptr<Api> api, SyncDeviceInfo device, Output& output, PlayerOptions options)
    : impl_(std::make_shared<Impl>()) {
  impl_->owner = this;
  impl_->local = options.local || api->options().api_key.empty();
  if (!impl_->local) impl_->sync = std::make_unique<SyncClient>(api->options(), device);
  impl_->api = std::move(api);
  impl_->device = std::move(device);
  impl_->plays = std::move(options.pending_plays);
  impl_->opt = std::move(options);
  impl_->output = &output;
  impl_->attach(output);

  if (impl_->local) {
    // Always the device that plays. A saved queue is shown, not played: starting the
    // application never makes a sound.
    auto& i = *impl_;
    i.active = true;
    if (i.opt.local_queue) i.server = *i.opt.local_queue;
    i.server.active_device_id = i.device.device_id;
    i.server.playing = false;
    for (const auto& e : i.server.queue)
      if (e.entry_id.rfind("local-", 0) == 0)
        i.local_ids = std::max<uint64_t>(i.local_ids, std::strtoull(e.entry_id.c_str() + 6, nullptr, 10));
    if (const QueueEntry* c = i.server.current()) {
      i.entry = c->entry_id;
      i.track = c->track_id;
      i.position = i.server.position_ms / 1000.0;
    }
    if (i.server.volume) i.volume = *i.server.volume;
    if (i.server.muted) i.muted = *i.server.muted;
    if (i.server.repeat) i.repeat = *i.server.repeat;
    return;
  }
  std::weak_ptr<Worker> w = impl_->worker;
  Impl* self = impl_.get();
  impl_->sync->on_change = [w, self](const SyncState& s, unsigned what) {
    if (auto worker = w.lock()) worker->post([self, s, what] { self->on_sync(s, what); });
  };
  impl_->sync->on_error = [w, self](const std::string& message) {
    if (auto worker = w.lock())
      worker->post([self, message] {
        if (self->owner->on_error) self->owner->on_error(message);
      });
  };
}

Player::~Player() { stop(); }

void Player::start() {
  impl_->worker->start();
  if (impl_->sync)
    impl_->sync->start();
  else
    impl_->post([i = impl_.get()] {
      i->out().set_volume(i->volume);
      i->out().set_muted(i->muted);
      i->publish(player_queue | player_playback | player_connection);
    });
}

void Player::stop() {
  if (impl_->sync) impl_->sync->stop();
  impl_->worker->stop();
  // Nothing runs on the worker now.
  auto& i = *impl_;
  if (i.loaded) i.out().stop();
  if (i.loaded) i.position = i.out().position();
  i.loaded = i.playing = false;
  i.active = i.local;
  i.server.playing = false;
  i.save_local();
  i.pending.clear();
  i.provisional.reset();
  i.progress_timer = i.retry_timer = 0;
  i.status = SyncStatus::stopped;
  std::lock_guard lock(i.pub_mutex);
  i.pub.connection = SyncStatus::stopped;
  i.pub.active = false;
  i.pub.playing = false;
  i.pub_loaded = false;
}

PlayerState Player::state() const {
  std::lock_guard lock(impl_->pub_mutex);
  return impl_->pub;
}

int64_t Player::position_ms() const {
  {
    std::lock_guard lock(impl_->pub_mutex);
    if (impl_->pub.active) {
      if (!impl_->pub_loaded) return impl_->pub_position_ms;
      return static_cast<int64_t>(std::llround(impl_->output.load()->position() * 1000));
    }
  }
  return impl_->sync ? impl_->sync->position_now() : 0;
}

SyncClient* Player::sync() { return impl_->sync.get(); }

void Player::append(std::vector<std::string> track_ids) {
  impl_->post([i = impl_.get(), ids = std::move(track_ids)] { i->edit({QueueOp::append(ids)}); });
}

void Player::play_next(std::vector<std::string> track_ids) {
  impl_->post([i = impl_.get(), ids = std::move(track_ids)] {
    auto anchor = i->active ? i->entry : i->server.current_entry_id;
    if (anchor && i->index_of(anchor))
      i->edit({QueueOp::insert_after(ids, *anchor)});
    else
      i->edit({QueueOp::append(ids)});
  });
}

void Player::insert_at(std::vector<std::string> track_ids, int index) {
  impl_->post([i = impl_.get(), ids = std::move(track_ids), index] { i->edit({QueueOp::insert_at(ids, index)}); });
}

void Player::remove(std::vector<std::string> entry_ids) {
  impl_->post([i = impl_.get(), ids = std::move(entry_ids)] { i->edit({QueueOp::remove(ids)}); });
}

void Player::move(const std::string& entry_id, int to_index) {
  impl_->post([i = impl_.get(), entry_id, to_index] { i->edit({QueueOp::move(entry_id, to_index)}); });
}

void Player::clear() {
  impl_->post([i = impl_.get()] { i->edit({QueueOp::clear()}); });
}

void Player::play_tracks(std::vector<std::string> track_ids, int index) {
  impl_->post([i = impl_.get(), track_ids = std::move(track_ids), index] {
    if (track_ids.empty()) return;
    const int at = std::clamp(index, 0, static_cast<int>(track_ids.size()) - 1);
    if (i->local) {
      i->edit({QueueOp::replace(track_ids, at)});
      if (const QueueEntry* c = i->server.current()) i->go(*c);
      i->publish(player_playback);
      return;
    }
    const bool here = i->active || i->should_take_over();
    if (!i->sync->replace(track_ids, at)) return;
    if (!here) {
      i->sync->play();  // the active device starts it
      return;
    }
    if (!i->active) {
      i->active = true;
      i->pending.clear();
      if (i->server.active_device_id && *i->server.active_device_id != i->device.device_id)
        i->sync->transfer(i->device.device_id);
    }
    // Start now; the entry id follows with the server's state.
    i->provisional = track_ids[static_cast<size_t>(at)];
    i->provisional_revision = i->server.revision;
    i->provisional_since = now_ms();
    i->failures = 0;
    i->retried_at = -1;
    i->load(std::nullopt, *i->provisional, 0, true);
    i->publish(player_playback);
  });
}

void Player::play() {
  impl_->post([i = impl_.get()] {
    if (i->active) {
      if (i->loaded) {
        i->out().set_paused(false);
        i->playing = true;
        i->schedule_progress();
      } else if (!i->track.empty()) {
        i->load(i->entry, i->track, i->position, true);
      } else if (!i->server.queue.empty()) {
        i->load(i->server.queue.front().entry_id, i->server.queue.front().track_id, 0, true);
      }
      i->report();
    } else if (i->should_take_over()) {
      i->take_over(true);
    } else {
      i->sync->play();
    }
    i->publish(player_playback);
  });
}

void Player::pause() {
  impl_->post([i = impl_.get()] {
    if (i->active) {
      if (i->loaded) {
        i->position = i->out().position();
        i->out().set_paused(true);
      }
      i->playing = false;
      i->schedule_progress();
      i->report();
    } else {
      i->sync->pause();
    }
    i->publish(player_playback);
  });
}

void Player::toggle() {
  if (state().playing)
    pause();
  else
    play();
}

void Player::next() {
  impl_->post([i = impl_.get()] {
    if (i->active)
      i->step_next();
    else
      i->sync->next();
    i->publish(player_playback);
  });
}

void Player::previous() {
  impl_->post([i = impl_.get()] {
    if (!i->active) {
      i->sync->previous();
      return;
    }
    auto idx = i->index_of(i->entry);
    const bool wrap = i->repeat == "all" && !i->server.queue.empty();
    if (i->local_position() > 3 || !idx || (*idx == 0 && !wrap)) {
      if (i->loaded)
        i->out().seek(0);
      else
        i->position = 0;
      i->report();
    } else {
      i->go(*idx == 0 ? i->server.queue.back() : i->server.queue[*idx - 1]);
    }
    i->publish(player_playback);
  });
}

void Player::seek(int64_t position_ms) {
  impl_->post([i = impl_.get(), position_ms] {
    if (!i->active) {
      i->sync->seek(position_ms);
      return;
    }
    const double at = std::max<int64_t>(0, position_ms) / 1000.0;
    if (i->loaded)
      i->out().seek(at);
    else
      i->position = at;
    i->report();
    i->publish(player_playback);
  });
}

void Player::jump(const std::string& entry_id) {
  impl_->post([i = impl_.get(), entry_id] {
    if (!i->active && !i->should_take_over()) {
      i->sync->jump(entry_id);
      i->sync->play();
      return;
    }
    auto idx = i->index_of(entry_id);
    if (!idx) return;
    if (!i->active) i->take_over(false);
    i->go(i->server.queue[*idx]);
    i->publish(player_playback);
  });
}

void Player::set_volume(int volume) {
  impl_->post([i = impl_.get(), volume = std::clamp(volume, 0, 100)] {
    if (!i->active && i->server.active_device_id) {
      i->sync->set_volume(volume);
      return;
    }
    i->volume = volume;
    i->out().set_volume(volume);
    i->report();
    i->publish(player_playback);
  });
}

void Player::set_muted(bool muted) {
  impl_->post([i = impl_.get(), muted] {
    if (!i->active && i->server.active_device_id) {
      i->sync->set_muted(muted);
      return;
    }
    i->muted = muted;
    i->out().set_muted(muted);
    i->report();
    i->publish(player_playback);
  });
}

void Player::set_repeat(const std::string& mode) {
  if (mode != "off" && mode != "all" && mode != "one") return;
  impl_->post([i = impl_.get(), mode] {
    // Shown (and played by, when active) at once; the server's answer follows.
    i->repeat = mode;
    i->next_set = false;
    i->update_next();
    if (i->local) {
      i->server.repeat = mode;
      i->save_local();
    } else if (i->sync->set_repeat(mode)) {
      i->repeat_sent = mode;
      i->repeat_sent_at = now_ms();
    }
    i->publish(player_playback);
  });
}

void Player::play_here() {
  impl_->post([i = impl_.get()] {
    if (i->active || i->status != SyncStatus::connected) return;
    // A transfer keeps the place; the server's playback then makes this device follow.
    i->sync->transfer(i->device.device_id);
  });
}

void Player::set_output(Output& output) {
  impl_->post([i = impl_.get(), o = &output] {
    Output* old = i->output.load();
    if (old == o) return;
    double at = i->local_position();
    if (i->loaded) old->stop();
    old->set_events({});
    i->output = o;
    i->attach(*o);
    o->set_volume(i->volume);
    o->set_muted(i->muted);
    i->loaded = false;
    if (i->active && (i->playing || i->resume_wanted) && !i->track.empty()) {
      i->load(i->entry, i->track, at, true);
      i->report();
    } else {
      i->position = at;
    }
    i->stalled = false;
    i->publish(player_playback);
  });
}

}  // namespace eos::client
