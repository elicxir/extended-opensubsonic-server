// Player in local mode (a session without an API key): the queue is kept here and
// this device always plays. No server is needed.
#include <gtest/gtest.h>

#include <chrono>
#include <mutex>
#include <thread>

#include "eos/client/player.h"
#include "fake_output.h"

using namespace eos::client;
using eos::client::test::FakeOutput;

namespace {

template <class F>
bool eventually(F ok, int ms = 3000) {
  for (int waited = 0; waited < ms; waited += 10) {
    if (ok()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return ok();
}

// A Subsonic token session to a server that is not there: local mode, and every
// request fails as offline.
std::shared_ptr<Api> plain_server() {
  Options o;
  o.base_url = "http://127.0.0.1:9";
  o.username = "u";
  o.token = "t";
  o.salt = "s";
  o.connect_timeout_ms = 200;
  return std::make_shared<Api>(o);
}

struct Saved {
  std::mutex mutex;
  std::optional<SyncState> queue;
  std::vector<PlayRecord> plays;
};

PlayerOptions options(Saved& saved) {
  PlayerOptions o;
  o.stream_url = [](const std::string& t) { return "track:" + t; };
  o.save_local_queue = [&saved](const SyncState& s) {
    std::lock_guard lock(saved.mutex);
    saved.queue = s;
  };
  o.save_plays = [&saved](const std::vector<PlayRecord>& p) {
    std::lock_guard lock(saved.mutex);
    saved.plays = p;
  };
  return o;
}

std::vector<std::string> tracks_of(const PlayerState& s) {
  std::vector<std::string> v;
  for (const auto& e : s.shared.queue) v.push_back(e.track_id);
  return v;
}

}  // namespace

TEST(PlayerLocal, QueueEditsFollowTheServersRules) {
  Saved saved;
  FakeOutput out;
  Player p(plain_server(), {"desk", ""}, out, options(saved));
  p.start();
  ASSERT_TRUE(eventually([&] { return p.state().local && p.state().active; }));
  EXPECT_EQ(p.sync(), nullptr);

  p.play_tracks({"t1", "t2", "t3"}, 1);
  ASSERT_TRUE(eventually([&] { return out.url() == "track:t2"; }));
  EXPECT_EQ(out.next(), "track:t3");
  EXPECT_TRUE(p.state().playing);
  EXPECT_EQ(p.state().current_track_id, "t2");

  p.append({"t4"});
  p.play_next({"t9"});  // right after the current one
  ASSERT_TRUE(eventually([&] { return tracks_of(p.state()) == std::vector<std::string>{"t1", "t2", "t9", "t3", "t4"}; }));
  ASSERT_TRUE(eventually([&] { return out.next() == "track:t9"; }));

  // Removing the entry that plays goes on with the one that takes its place.
  auto current = *p.state().current_entry_id;
  p.remove({current});
  ASSERT_TRUE(eventually([&] { return out.url() == "track:t9"; }));
  EXPECT_EQ(p.state().current_track_id, "t9");

  // Moving keeps the current entry; next follows the new order.
  auto t4 = p.state().shared.queue.back().entry_id;
  p.move(t4, 2);
  ASSERT_TRUE(eventually([&] { return tracks_of(p.state()) == std::vector<std::string>{"t1", "t9", "t4", "t3"}; }));
  ASSERT_TRUE(eventually([&] { return out.next() == "track:t4"; }));

  // Removing the last entry while it plays is the end of the queue: it stops, at the
  // start of the new last one.
  p.jump(p.state().shared.queue.back().entry_id);
  ASSERT_TRUE(eventually([&] { return out.url() == "track:t3"; }));
  p.remove({*p.state().current_entry_id});
  ASSERT_TRUE(eventually([&] { return !p.state().playing && p.state().current_track_id == "t4"; }));

  p.clear();
  ASSERT_TRUE(eventually([&] { return p.state().shared.queue.empty(); }));
  EXPECT_TRUE(out.url().empty());
  EXPECT_FALSE(p.state().playing);
}

TEST(PlayerLocal, TransportRepeatAndPlays) {
  Saved saved;
  FakeOutput out;
  Player p(plain_server(), {"desk", ""}, out, options(saved));
  p.start();
  p.play_tracks({"t1", "t2"}, 0);
  ASSERT_TRUE(eventually([&] { return out.url() == "track:t1"; }));

  p.pause();
  ASSERT_TRUE(eventually([&] { return out.paused() && !p.state().playing; }));
  p.toggle();
  ASSERT_TRUE(eventually([&] { return !out.paused(); }));
  p.seek(42000);
  ASSERT_TRUE(eventually([&] { return out.position() == 42; }));
  p.set_volume(35);
  ASSERT_TRUE(eventually([&] { return out.volume() == 35 && p.state().volume == 35; }));

  // Gapless to the second; its end ends the queue (repeat off). Both plays are kept,
  // since the server cannot be reached.
  out.end_track();
  ASSERT_TRUE(eventually([&] { return p.state().current_track_id == "t2"; }));
  ASSERT_EQ(out.next(), "");
  out.end_track();
  ASSERT_TRUE(eventually([&] { return !p.state().playing; }));
  ASSERT_TRUE(eventually([&] {
    std::lock_guard lock(saved.mutex);
    return saved.plays.size() == 2;
  }));
  {
    std::lock_guard lock(saved.mutex);
    EXPECT_EQ(saved.plays[0].track_id, "t1");
    EXPECT_EQ(saved.plays[1].track_id, "t2");
  }

  // Repeat all: the last goes on to the first; repeat one: the same again.
  p.set_repeat("all");
  p.play();
  ASSERT_TRUE(eventually([&] { return out.url() == "track:t2" && out.next() == "track:t1"; }));
  out.end_track();
  ASSERT_TRUE(eventually([&] { return p.state().current_track_id == "t1"; }));
  p.set_repeat("one");
  ASSERT_TRUE(eventually([&] { return out.next().empty(); }));
  out.end_track();
  ASSERT_TRUE(eventually([&] { return out.url() == "track:t1" && p.state().playing; }));

  // previous: past 3 s the same track; at its start, with repeat off, still the same.
  p.set_repeat("off");
  p.next();
  ASSERT_TRUE(eventually([&] { return out.url() == "track:t2"; }));
  p.previous();
  ASSERT_TRUE(eventually([&] { return out.url() == "track:t1"; }));
}

TEST(PlayerLocal, SavedQueueIsShownNotPlayed) {
  Saved saved;
  {
    FakeOutput out;
    Player p(plain_server(), {"desk", ""}, out, options(saved));
    p.start();
    p.play_tracks({"t1", "t2", "t3"}, 1);
    ASSERT_TRUE(eventually([&] { return out.url() == "track:t2"; }));
    p.seek(30000);
    p.set_repeat("one");
    p.pause();
    ASSERT_TRUE(eventually([&] {
      std::lock_guard lock(saved.mutex);
      return saved.queue && !saved.queue->playing && saved.queue->position_ms == 30000 &&
             saved.queue->repeat == "one";
    }));
  }
  FakeOutput out;
  PlayerOptions o = options(saved);
  {
    std::lock_guard lock(saved.mutex);
    o.local_queue = saved.queue;
  }
  Player p(plain_server(), {"desk", ""}, out, o);
  p.start();
  ASSERT_TRUE(eventually([&] { return p.state().current_track_id == "t2"; }));
  EXPECT_FALSE(p.state().playing);
  EXPECT_EQ(out.url(), "");  // starting the app makes no sound
  EXPECT_EQ(p.position_ms(), 30000);
  EXPECT_EQ(p.state().repeat, "one");  // kept with the queue
  p.play();
  ASSERT_TRUE(eventually([&] { return out.url() == "track:t2"; }));
  EXPECT_EQ(out.start(), 30);
  // New entries do not take the ids of the restored ones.
  p.append({"t4"});
  ASSERT_TRUE(eventually([&] { return p.state().shared.queue.size() == 4; }));
  auto q = p.state().shared.queue;
  for (size_t i = 0; i + 1 < q.size(); ++i) EXPECT_NE(q[i].entry_id, q.back().entry_id);
}
