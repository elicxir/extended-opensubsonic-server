// The JSON of /ext/session (docs/sync.md), apart from the connection, so it can be
// tested without a server.
#pragma once

#include <nlohmann/json.hpp>
#include <string>

#include "eos/client/sync.h"

namespace eos::client::sync_message {

using nlohmann::json;

json hello(const SyncDeviceInfo& device, const std::string& client);
json edit(const std::vector<QueueOp>& ops);
json op(const QueueOp& op);
json control(const std::string& action, json values = json::object());
json progress(const Progress& p);
json transfer(const std::string& target_device_id);
json forget(const std::string& device_id);

// What one message from the server did to `state`.
struct Applied {
  unsigned changes = 0;  // SyncChange bits
  std::optional<std::string> error;  // an `error` message
};

// Reads one message into `state`. Unknown types are ignored; a malformed message
// throws nlohmann::json::exception.
Applied apply(SyncState& state, const json& message);

}  // namespace eos::client::sync_message
