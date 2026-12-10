#pragma once

// The play queue of a user as the database keeps it. The OpenSubsonic play queue methods
// and /ext/session read and write the same queue, through here.

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "db/database.h"

namespace eos::sync {

struct QueueEntry {
  std::string entry_id;  // names this place in the queue: a song can be in it twice
  std::string track_id;
};

struct StoredQueue {
  int64_t revision = 0;  // one more with every change of the entries
  std::optional<int64_t> current_index;
  int64_t position_ms = 0;
  std::string active_device;  // empty: none
  int64_t changed_at = 0;
  std::string changed_by;
  std::vector<QueueEntry> entries;
  // off, all, one. Empty when writing: the stored one stays ("off" for a new queue).
  std::optional<std::string> repeat;
};

// The user's queue, or nothing when none was ever saved.
std::optional<StoredQueue> read_queue(db::Connection& c, int64_t user_id);

// Writes the whole queue in place of the stored one. Run inside a transaction.
void write_queue(db::Connection& w, int64_t user_id, const StoredQueue& q);

// Writes only where playback is (current_index, position_ms, active_device, and repeat
// when given); the entries and the rest stay as stored. A queue that was never saved gets its row from `q`.
void write_queue_position(db::Connection& w, int64_t user_id, const StoredQueue& q);

}  // namespace eos::sync
