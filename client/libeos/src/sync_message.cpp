#include "sync_message.h"

#include "parse.h"

namespace eos::client::sync_message {

json hello(const SyncDeviceInfo& device, const std::string& client) {
  json j = {{"type", "hello"}, {"deviceId", device.device_id}, {"client", client}};
  if (!device.device_name.empty()) j["deviceName"] = device.device_name;
  return j;
}

json op(const QueueOp& o) {
  json j = {{"op", o.op}};
  if (o.op == "replace") {
    j["tracks"] = o.tracks;
    if (o.index) j["currentIndex"] = *o.index;
    if (o.position_ms) j["positionMs"] = *o.position_ms;
  } else if (o.op == "insert") {
    j["tracks"] = o.tracks;
    if (o.after_entry_id)
      j["afterEntryId"] = *o.after_entry_id;
    else if (o.index)
      j["index"] = *o.index;
  } else if (o.op == "remove") {
    j["entryIds"] = o.entry_ids;
  } else if (o.op == "move") {
    j["entryId"] = o.entry_ids.empty() ? std::string() : o.entry_ids.front();
    j["toIndex"] = o.index.value_or(0);
  }
  return j;
}

json edit(const std::vector<QueueOp>& ops) {
  json list = json::array();
  for (const auto& o : ops) list.push_back(op(o));
  return {{"type", "queue.edit"}, {"ops", list}};
}

json control(const std::string& action, json values) {
  json j = {{"type", "control"}, {"action", action}};
  j.update(values);
  return j;
}

json progress(const Progress& p) {
  json j = {{"type", "progress"}, {"positionMs", p.position_ms}, {"playing", p.playing}};
  if (p.entry_id) j["entryId"] = *p.entry_id;
  if (p.volume) j["volume"] = *p.volume;
  if (p.muted) j["muted"] = *p.muted;
  if (p.seq) j["seq"] = *p.seq;
  return j;
}

json transfer(const std::string& target_device_id) {
  return {{"type", "transfer"}, {"targetDeviceId", target_device_id}};
}

json forget(const std::string& device_id) { return {{"type", "forget"}, {"deviceId", device_id}}; }

namespace {

void read_playback(SyncState& s, const json& m) {
  s.revision = parse::get<int64_t>(m, "revision", s.revision);
  s.current_entry_id = parse::opt<std::string>(m, "currentEntryId");
  s.position_ms = parse::get<int64_t>(m, "positionMs");
  s.playing = parse::get<bool>(m, "playing");
  s.active_device_id = parse::opt<std::string>(m, "activeDeviceId");
  s.volume = parse::opt<int>(m, "volume");
  s.muted = parse::opt<bool>(m, "muted");
  s.repeat = parse::opt<std::string>(m, "repeat");
  s.seq = parse::get<int64_t>(m, "seq", s.seq);
  s.at = parse::get<int64_t>(m, "at");
  // A device becomes active by its first progress, which sends no `devices`: keep
  // the list in step with the playback.
  for (auto& d : s.devices) {
    d.active = s.active_device_id && d.id == *s.active_device_id;
    if (d.active && s.volume) d.volume = *s.volume;
    if (d.active && s.muted) d.muted = *s.muted;
  }
}

}  // namespace

Applied apply(SyncState& s, const json& m) {
  Applied out;
  const auto type = parse::get<std::string>(m, "type");
  if (type == "state") {
    s.queue = parse::list(m, "queue", [](const json& e) {
      return QueueEntry{parse::get<std::string>(e, "entryId"), parse::get<std::string>(e, "trackId")};
    });
    read_playback(s, m);
    out.changes = sync_queue | sync_playback;
  } else if (type == "playback") {
    read_playback(s, m);
    out.changes = sync_playback;
  } else if (type == "devices") {
    s.devices = parse::list(m, "devices", [](const json& d) {
      SyncDevice v;
      v.id = parse::get<std::string>(d, "id");
      v.name = parse::get<std::string>(d, "name");
      v.client = parse::get<std::string>(d, "client");
      v.connected = parse::get<bool>(d, "connected");
      v.active = parse::get<bool>(d, "active");
      v.volume = parse::get<int>(d, "volume", 100);
      v.muted = parse::get<bool>(d, "muted");
      return v;
    });
    out.changes = sync_devices;
  } else if (type == "error") {
    out.error = parse::get<std::string>(m, "message", "Error");
  }
  return out;
}

}  // namespace eos::client::sync_message
