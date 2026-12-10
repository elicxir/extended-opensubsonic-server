// The /ext/session messages, without a server.
#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include "eos/client/sync.h"
#include "sync_message.h"

using namespace eos::client;
using nlohmann::json;

TEST(Sync, SessionUrl) {
  EXPECT_EQ(session_url("http://nas:4540"), "ws://nas:4540/ext/session");
  EXPECT_EQ(session_url("https://example.org/eos/"), "wss://example.org/eos/ext/session");
}

TEST(Sync, OutgoingMessages) {
  EXPECT_EQ(sync_message::hello({"pi", "Living room"}, "eos-pi"),
            json({{"type", "hello"}, {"deviceId", "pi"}, {"deviceName", "Living room"}, {"client", "eos-pi"}}));
  EXPECT_FALSE(sync_message::hello({"pi", ""}, "x").contains("deviceName"));

  auto e = sync_message::edit({QueueOp::replace({"t1", "t2"}, 1, 5000), QueueOp::insert_after({"t3"}, "E1"),
                               QueueOp::insert_at({"t4"}, 0), QueueOp::append({"t5"}), QueueOp::remove({"E2"}),
                               QueueOp::move("E3", 2), QueueOp::clear()});
  EXPECT_EQ(e["type"], "queue.edit");
  EXPECT_EQ(e["ops"][0], json({{"op", "replace"}, {"tracks", {"t1", "t2"}}, {"currentIndex", 1}, {"positionMs", 5000}}));
  EXPECT_EQ(e["ops"][1], json({{"op", "insert"}, {"tracks", {"t3"}}, {"afterEntryId", "E1"}}));
  EXPECT_EQ(e["ops"][2], json({{"op", "insert"}, {"tracks", {"t4"}}, {"index", 0}}));
  EXPECT_EQ(e["ops"][3], json({{"op", "insert"}, {"tracks", {"t5"}}}));
  EXPECT_EQ(e["ops"][4], json({{"op", "remove"}, {"entryIds", {"E2"}}}));
  EXPECT_EQ(e["ops"][5], json({{"op", "move"}, {"entryId", "E3"}, {"toIndex", 2}}));
  EXPECT_EQ(e["ops"][6], json({{"op", "clear"}}));

  EXPECT_EQ(sync_message::control("seek", {{"positionMs", 1000}}),
            json({{"type", "control"}, {"action", "seek"}, {"positionMs", 1000}}));
  EXPECT_EQ(sync_message::progress({.entry_id = "E1", .position_ms = 42000, .playing = true, .volume = 60}),
            json({{"type", "progress"}, {"entryId", "E1"}, {"positionMs", 42000}, {"playing", true}, {"volume", 60}}));
  EXPECT_EQ(sync_message::control("repeat", {{"mode", "all"}}),
            json({{"type", "control"}, {"action", "repeat"}, {"mode", "all"}}));
  EXPECT_EQ(sync_message::progress({.position_ms = 0, .playing = false, .seq = 3}),
            json({{"type", "progress"}, {"positionMs", 0}, {"playing", false}, {"seq", 3}}));
  EXPECT_EQ(sync_message::transfer("phone"), json({{"type", "transfer"}, {"targetDeviceId", "phone"}}));
  EXPECT_EQ(sync_message::forget("old"), json({{"type", "forget"}, {"deviceId", "old"}}));
}

TEST(Sync, IncomingMessages) {
  SyncState s;
  auto a = sync_message::apply(s, json::parse(R"({"type":"devices","devices":[
      {"id":"pi","name":"Pi","client":"eos-pi","connected":true,"active":false,"volume":60,"muted":false},
      {"id":"pc","name":"PC","client":"kleulir","connected":false,"active":false,"volume":80,"muted":true}]})"));
  EXPECT_EQ(a.changes, sync_devices);
  ASSERT_EQ(s.devices.size(), 2u);
  EXPECT_EQ(s.devices[1].name, "PC");
  EXPECT_TRUE(s.devices[1].muted);

  a = sync_message::apply(s, json::parse(R"({"type":"state","revision":3,
      "queue":[{"entryId":"E1","trackId":"T1"},{"entryId":"E2","trackId":"T2"}],
      "currentEntryId":"E2","positionMs":42000,"playing":true,"activeDeviceId":"pi",
      "volume":55,"muted":false,"repeat":"all","seq":7,"at":1795750000000})"));
  EXPECT_EQ(a.changes, sync_queue | sync_playback);
  EXPECT_EQ(s.repeat, "all");
  EXPECT_EQ(s.seq, 7);
  EXPECT_EQ(s.revision, 3);
  EXPECT_EQ(s.queue, (std::vector<QueueEntry>{{"E1", "T1"}, {"E2", "T2"}}));
  EXPECT_EQ(s.current_index(), 1u);
  EXPECT_EQ(s.current()->track_id, "T2");
  EXPECT_EQ(s.position_at(1795750003000), 45000);
  // The device list follows the playback's active device and its volume.
  EXPECT_TRUE(s.devices[0].active);
  EXPECT_EQ(s.devices[0].volume, 55);

  a = sync_message::apply(s, json::parse(R"({"type":"playback","revision":3,"currentEntryId":null,
      "positionMs":0,"playing":false,"activeDeviceId":null,"volume":null,"muted":null,"at":1795750009000})"));
  EXPECT_EQ(a.changes, sync_playback);
  EXPECT_FALSE(s.current());
  EXPECT_FALSE(s.volume);
  EXPECT_FALSE(s.repeat);  // a server that keeps none
  EXPECT_EQ(s.position_at(1795750099000), 0);  // paused: stays
  EXPECT_FALSE(s.devices[0].active);
  EXPECT_EQ(s.queue.size(), 2u);  // playback leaves the queue alone

  a = sync_message::apply(s, json::parse(R"({"type":"error","message":"No such entry: X"})"));
  EXPECT_EQ(a.changes, 0u);
  EXPECT_EQ(a.error, "No such entry: X");
  EXPECT_EQ(sync_message::apply(s, json::parse(R"({"type":"later"})")).changes, 0u);
  EXPECT_THROW(sync_message::apply(s, json::parse(R"({"type":"state","revision":"three"})")), json::exception);
}

TEST(Sync, NotConnected) {
  SyncClient sync({.base_url = "http://127.0.0.1:9", .api_key = "k"}, {"dev", ""});
  EXPECT_EQ(sync.status(), SyncStatus::stopped);
  EXPECT_FALSE(sync.play());
  EXPECT_FALSE(sync.replace({"t1"}));
  sync.start();
  EXPECT_NE(sync.status(), SyncStatus::connected);
  EXPECT_FALSE(sync.next());
  sync.stop();
  EXPECT_EQ(sync.status(), SyncStatus::stopped);
}
