#include "sync/queue_store.h"

namespace eos::sync {
namespace {

std::optional<std::string> device_or_null(const StoredQueue& q) {
  return q.active_device.empty() ? std::nullopt : std::optional(q.active_device);
}

// The row of the queue itself. `on_conflict` is what an existing row takes; repeat is
// written only when given.
void write_head(db::Connection& w, int64_t user_id, const StoredQueue& q, const char* on_conflict) {
  w.run(std::string("INSERT INTO play_queue (user_id, revision, current_index, position_ms, active_device_id, "
                    "changed_at, changed_by, repeat) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, COALESCE(?8, 'off')) "
                    "ON CONFLICT(user_id) DO UPDATE SET repeat = COALESCE(?8, repeat), ") +
            on_conflict,
        user_id, q.revision, q.current_index, q.position_ms, device_or_null(q), q.changed_at, q.changed_by, q.repeat);
}

}  // namespace

std::optional<StoredQueue> read_queue(db::Connection& c, int64_t user_id) {
  auto st = c.prepare(
      "SELECT revision, current_index, position_ms, COALESCE(active_device_id, ''), changed_at, "
      "COALESCE(changed_by, ''), repeat FROM play_queue WHERE user_id = ?");
  st.bind(1, user_id);
  if (!st.step()) return std::nullopt;
  StoredQueue q{st.int64(0), st.opt_int64(1), st.int64(2), st.text(3), st.int64(4), st.text(5), {}, st.text(6)};
  auto e = c.prepare("SELECT entry_id, track_id FROM play_queue_entry WHERE user_id = ? ORDER BY position");
  e.bind(1, user_id);
  while (e.step()) q.entries.push_back({e.text(0), e.text(1)});
  return q;
}

void write_queue(db::Connection& w, int64_t user_id, const StoredQueue& q) {
  write_head(w, user_id, q,
             "revision = ?2, current_index = ?3, position_ms = ?4, active_device_id = ?5, changed_at = ?6, "
             "changed_by = ?7");
  w.run("DELETE FROM play_queue_entry WHERE user_id = ?", user_id);
  int64_t pos = 0;
  for (const auto& e : q.entries)
    w.run("INSERT INTO play_queue_entry (user_id, position, entry_id, track_id) VALUES (?, ?, ?, ?)", user_id, pos++,
          e.entry_id, e.track_id);
}

void write_queue_position(db::Connection& w, int64_t user_id, const StoredQueue& q) {
  write_head(w, user_id, q, "current_index = ?3, position_ms = ?4, active_device_id = ?5");
}

}  // namespace eos::sync
