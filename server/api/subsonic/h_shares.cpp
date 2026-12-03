// getShares, createShare, updateShare, deleteShare: share links (OpenSubsonic).
// A share is a list of songs fixed when it is made; anyone with its link can play
// them at /share/<id> (api/share.h) until it expires.
#include "api/share.h"
#include "api/subsonic/builders.h"
#include "api/subsonic/router.h"
#include "core/ids.h"

namespace eos::api {
namespace {

constexpr size_t kMaxShareSongs = 2000;

void require_sharing(Ctx& c) {
  if (!c.svc.share_enabled()) throw SubsonicError(err::not_authorized, "Sharing is turned off on this server");
}

Node share_node(Ctx& c, const ShareRow& s) {
  Node n("share");
  n.set("id", s.id)
      .set("url", share_base_url(c.svc, c.req) + "/share/" + s.id)
      .set_nonempty("description", s.description)
      .set("username", s.owner)
      .set("created", iso_time(s.created))
      .set("visitCount", s.visit_count);
  if (s.expires) n.set("expires", iso_time(*s.expires));
  if (s.last_visited) n.set("lastVisited", iso_time(*s.last_visited));
  Loader loader(c.db, c.user.id, c.svc.cfg.show_virtual_albums);
  n.list("entry", loader.songs(share_tracks(c.db, s.id), "entry"));
  return n;
}

void add_shares(Ctx& c, Node& root, std::vector<ShareRow> shares) {
  std::vector<Node> nodes;
  for (const auto& s : shares) nodes.push_back(share_node(c, s));
  Node n("shares");
  n.list("share", std::move(nodes), true);
  root.child(std::move(n));
}

// A share the caller may change: their own, or any for an administrator.
ShareRow changeable_share(Ctx& c, const std::string& id) {
  auto s = load_share(c.db, id);
  if (!s || (s->owner_id != c.user.id && !c.user.admin)) throw SubsonicError(err::not_found, "Share not found");
  return *s;
}

// Songs for the ids of createShare: songs as they are, albums and playlists (that the
// caller can see) as their songs.
std::vector<std::string> resolve_songs(Ctx& c, const std::vector<std::string>& ids) {
  Loader loader(c.db, c.user.id, c.svc.cfg.show_virtual_albums);
  std::vector<std::string> out;
  for (const auto& id : ids) {
    if (c.db.scalar_int("SELECT 1 FROM track WHERE id = ? AND missing = 0", id)) {
      out.push_back(id);
    } else if (c.db.scalar_int("SELECT 1 FROM album WHERE id = ?", id)) {
      auto tracks = loader.album_track_ids(id);
      out.insert(out.end(), tracks.begin(), tracks.end());
    } else if (c.db.scalar_int("SELECT 1 FROM playlist WHERE id = ? AND (owner_id = ? OR public = 1)", id,
                               c.user.id)) {
      auto tracks = loader.ids(
          "SELECT e.track_id FROM playlist_entry e JOIN track t ON t.id = e.track_id "
          "WHERE e.playlist_id = ? AND t.missing = 0 ORDER BY e.position",
          id);
      out.insert(out.end(), tracks.begin(), tracks.end());
    } else {
      throw SubsonicError(err::not_found, "Not found: " + id);
    }
    if (out.size() > kMaxShareSongs)
      throw SubsonicError(err::generic, std::format("A share holds at most {} songs", kMaxShareSongs));
  }
  if (out.empty()) throw SubsonicError(err::generic, "Nothing to share");
  return out;
}

// expires: milliseconds since 1970. 0 or less means never.
std::optional<int64_t> expires_param(Ctx& c) {
  auto v = c.opt_int("expires");
  if (!v || *v <= 0) return std::nullopt;
  return v;
}

}  // namespace

void add_share_handlers(HandlerTable& t) {
  t.add("getShares", [](Ctx& c, Node& root) {
    require_sharing(c);
    std::vector<ShareRow> shares;
    auto st = c.db.prepare("SELECT id FROM share WHERE owner_id = ? ORDER BY created_at DESC");
    st.bind(1, c.user.id);
    while (st.step())
      if (auto s = load_share(c.db, st.text(0))) shares.push_back(std::move(*s));
    add_shares(c, root, std::move(shares));
  });

  t.add("createShare", [](Ctx& c, Node& root) {
    require_sharing(c);
    auto ids = c.params("id");
    if (ids.empty()) throw SubsonicError(err::missing_param, "Required parameter is missing: id");
    auto songs = resolve_songs(c, ids);
    auto description = c.param("description").value_or("");
    auto expires = expires_param(c);
    auto id = ids::random_id();
    c.write([&](db::Connection& w) {
      db::Transaction tx(w);
      w.run("INSERT INTO share (id, owner_id, description, created_at, expires_at) VALUES (?, ?, ?, ?, ?)", id,
            c.user.id, description.empty() ? std::optional<std::string>() : std::optional(description),
            db::now_ms(), expires);
      int64_t pos = 0;
      for (const auto& track : songs)
        w.run("INSERT INTO share_entry (share_id, position, track_id) VALUES (?, ?, ?)", id, pos++, track);
      tx.commit();
    });
    auto s = load_share(c.db, id);
    if (!s) throw SubsonicError(err::generic, "Share was not saved");
    add_shares(c, root, {*s});
  });

  t.add("updateShare", [](Ctx& c, Node&) {
    require_sharing(c);
    auto s = changeable_share(c, c.require("id"));
    auto description = c.param("description");
    bool set_expires = c.param("expires").has_value();
    auto expires = expires_param(c);
    c.write([&](db::Connection& w) {
      if (description)
        w.run("UPDATE share SET description = ? WHERE id = ?",
              description->empty() ? std::optional<std::string>() : description, s.id);
      if (set_expires) w.run("UPDATE share SET expires_at = ? WHERE id = ?", expires, s.id);
    });
  });

  t.add("deleteShare", [](Ctx& c, Node&) {
    auto s = changeable_share(c, c.require("id"));
    c.write([&](db::Connection& w) { w.run("DELETE FROM share WHERE id = ?", s.id); });
  });
}

}  // namespace eos::api
