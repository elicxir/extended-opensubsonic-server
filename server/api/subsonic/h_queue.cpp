// getPlayQueue, savePlayQueue, getPlayQueueByIndex, savePlayQueueByIndex.
// Both forms read and write the same per-user queue that /ext/session (M5) shares.
#include "api/subsonic/builders.h"
#include "api/subsonic/router.h"
#include "core/ids.h"
#include "sync/queue_store.h"

namespace eos::api {
namespace {

// The saved queue, or nothing when it has no songs.
std::optional<sync::StoredQueue> load_queue(db::Connection& db, int64_t user) {
  auto q = sync::read_queue(db, user);
  if (!q || q->entries.empty()) return std::nullopt;
  return q;
}

std::vector<std::string> tracks_of(const sync::StoredQueue& q) {
  std::vector<std::string> out;
  for (const auto& e : q.entries) out.push_back(e.track_id);
  return out;
}

void save_queue(Ctx& c, const std::vector<std::string>& tracks, std::optional<int64_t> current_index,
                int64_t position_ms) {
  for (const auto& id : tracks)
    if (!song_known(c.db, id)) throw SubsonicError(err::not_found, "Song not found: " + id);
  c.write([&](db::Connection& w) {
    // What a client of this API does not say stays: the device that plays, and the count
    // of revisions goes on from the stored one.
    auto q = sync::read_queue(w, c.user.id).value_or(sync::StoredQueue{});
    ++q.revision;
    q.current_index = current_index;
    q.position_ms = position_ms;
    q.changed_at = db::now_ms();
    q.changed_by = c.client;
    q.entries.clear();
    for (const auto& t : tracks) q.entries.push_back({ids::random_id(), t});
    sync::write_queue(w, c.user.id, q);
  });
  // Devices following the queue over /ext/session get the new one right away.
  if (c.svc.hub) c.svc.hub->queue_replaced(c.user.id);
}

}  // namespace

void add_queue_handlers(HandlerTable& t) {
  t.add("getPlayQueue", [](Ctx& c, Node& root) {
    if (c.svc.hub) c.svc.hub->flush(c.user.id);  // the live position, not the last saved one
    auto q = load_queue(c.db, c.user.id);
    if (!q) return;
    auto tracks = tracks_of(*q);
    Node n("playQueue");
    if (q->current_index && *q->current_index < static_cast<int64_t>(tracks.size()))
      n.set("current", tracks[static_cast<size_t>(*q->current_index)]);
    n.set("position", q->position_ms)
        .set("username", c.user.username)
        .set("changed", iso_time(q->changed_at))
        .set("changedBy", q->changed_by);
    n.list("entry", c.loader().songs(tracks, "entry"));
    root.child(std::move(n));
  });

  t.add("savePlayQueue", [](Ctx& c, Node&) {
    auto tracks = c.params("id");
    auto position = c.opt_int("position").value_or(0);
    std::optional<int64_t> index;
    if (auto current = c.param("current"); current && !tracks.empty()) {
      // With duplicates, pick the occurrence closest to the previous index.
      auto prev = load_queue(c.db, c.user.id);
      int64_t prev_index = prev && prev->current_index ? *prev->current_index : 0;
      for (size_t i = 0; i < tracks.size(); ++i) {
        if (tracks[i] != *current) continue;
        auto d = std::llabs(static_cast<int64_t>(i) - prev_index);
        if (!index || d < std::llabs(*index - prev_index)) index = static_cast<int64_t>(i);
      }
      if (!index) throw SubsonicError(err::generic, "current is not in the queue");
    } else if (!tracks.empty()) {
      index = 0;
    }
    save_queue(c, tracks, index, position);
  });

  t.add("getPlayQueueByIndex", [](Ctx& c, Node& root) {
    if (c.svc.hub) c.svc.hub->flush(c.user.id);
    auto q = load_queue(c.db, c.user.id);
    if (!q) return;
    Node n("playQueueByIndex");
    n.set_opt("currentIndex", q->current_index);
    n.set("position", q->position_ms)
        .set("username", c.user.username)
        .set("changed", iso_time(q->changed_at))
        .set("changedBy", q->changed_by);
    n.list("entry", c.loader().songs(tracks_of(*q), "entry"));
    root.child(std::move(n));
  });

  t.add("savePlayQueueByIndex", [](Ctx& c, Node&) {
    auto tracks = c.params("id");
    if (tracks.empty()) {  // no parameters: clear the queue
      save_queue(c, {}, std::nullopt, 0);
      return;
    }
    auto index = c.opt_int("currentIndex");
    if (!index) throw SubsonicError(err::missing_param, "Required parameter is missing: currentIndex");
    if (*index < 0 || *index >= static_cast<int64_t>(tracks.size()))
      throw SubsonicError(err::missing_param, "currentIndex is out of range");
    save_queue(c, tracks, index, c.opt_int("position").value_or(0));
  });
}

}  // namespace eos::api
