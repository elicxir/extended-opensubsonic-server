// /ext/artists/{id}/image: a picture of an artist, with where it came from. Pictures are
// put there by hand or by a tool; the server does not look for them. getCoverArt serves
// them under the artist's coverArt id.
#include <algorithm>

#include "api/ext/model.h"
#include "api/subsonic/builders.h"
#include "core/crypto.h"

namespace eos::api::ext {
namespace {

using njson = nlohmann::json;

constexpr size_t kMaxBytes = 10 * 1024 * 1024;

// The image type by its first bytes; empty when it is not one the server serves.
std::string sniff(const crypto::Bytes& b) {
  auto starts = [&](std::string_view magic, size_t at = 0) {
    return b.size() >= at + magic.size() &&
           std::equal(magic.begin(), magic.end(), b.begin() + static_cast<std::ptrdiff_t>(at),
                      [](char m, uint8_t x) { return static_cast<uint8_t>(m) == x; });
  };
  if (starts("\xFF\xD8\xFF")) return "image/jpeg";
  if (starts("\x89PNG\r\n\x1A\n")) return "image/png";
  if (starts("GIF8")) return "image/gif";
  if (starts("RIFF") && starts("WEBP", 8)) return "image/webp";
  return {};
}

void require_artist(db::Connection& db, const std::string& id) {
  if (!exists(db, "artist", id)) throw not_found("Artist not found: " + id);
}

std::optional<std::string> opt_text_field(const njson& b, const char* key) {
  if (!b.contains(key) || b[key].is_null()) return std::nullopt;
  if (!b[key].is_string()) throw bad_request(std::string(key) + " must be a string");
  auto v = b[key].get<std::string>();
  return v.empty() ? std::nullopt : std::optional(std::move(v));
}

json image_json(db::Connection& db, const std::string& artist) {
  auto st = db.prepare(
      "SELECT mime, LENGTH(data), source_url, license, credit, updated_at FROM artist_image WHERE artist_id = ?");
  st.bind(1, artist);
  if (!st.step()) throw not_found("This artist has no picture");
  auto text_or_null = [&](int col) { return st.is_null(col) ? json(nullptr) : json(st.text(col)); };
  return {{"artistId", artist},
          {"coverArt", artist_cover_id(artist, st.int64(5))},
          {"mime", st.text(0)},
          {"size", st.int64(1)},
          {"sourceUrl", text_or_null(2)},
          {"license", text_or_null(3)},
          {"credit", text_or_null(4)},
          {"updated", iso_time(st.int64(5))}};
}

// Artists as the list gives them: id, name, roles, how many albums are theirs and how
// many songs credit them, and coverArt for those with a picture. One artist when `only`
// is set, else everybody in reading order.
json artist_rows(db::Connection& db, const std::string* only) {
  json items = json::array();
  auto st = db.prepare(std::string(
      "SELECT a.id, a.name, a.sort_name, a.mbz_artist_id, ai.updated_at, "
      "  (SELECT json_group_array(role) FROM (SELECT DISTINCT p.role AS role FROM participant p "
      "   WHERE p.artist_id = a.id ORDER BY 1)), "
      "  (SELECT COUNT(DISTINCT p.entity_id) FROM participant p JOIN album al ON al.id = p.entity_id "
      "   WHERE p.entity_type = 'album' AND p.role = 'albumartist' AND p.artist_id = a.id AND al.missing = 0), "
      "  (SELECT COUNT(DISTINCT p.entity_id) FROM participant p JOIN track t ON t.id = p.entity_id "
      "   WHERE p.entity_type = 'track' AND p.artist_id = a.id AND t.missing = 0) "
      "FROM artist a LEFT JOIN artist_image ai ON ai.artist_id = a.id ") +
      (only ? "WHERE a.id = ?1 " : "") + "ORDER BY COALESCE(a.sort_name, a.name), a.id");
  if (only) st.bind(1, *only);
  while (st.step()) {
    json j = {{"id", st.text(0)},
              {"name", st.text(1)},
              {"sortName", st.is_null(2) ? json(nullptr) : json(st.text(2))},
              {"musicBrainzId", st.is_null(3) ? json(nullptr) : json(st.text(3))},
              {"roles", json::parse(st.text(5), nullptr, false)},
              {"albumCount", st.int64(6)},
              {"songCount", st.int64(7)}};
    if (!st.is_null(4)) j["coverArt"] = artist_cover_id(st.text(0), st.int64(4));
    items.push_back(std::move(j));
  }
  return items;
}

// The order the roles of an artist's page come in; anything else follows by name.
int role_rank(const std::string& role) {
  static const char* order[] = {"artist", "composer", "lyricist", "arranger", "conductor", "performer"};
  for (int i = 0; i < 6; ++i)
    if (role == order[i]) return i;
  return 6;
}

}  // namespace

void add_artist_image_routes(ExtRouter& r) {
  // Every artist, whatever they did (getArtists has the album artists only).
  r.add("GET", "/ext/artists", [](ExtCtx& c) { return ok({{"items", artist_rows(c.db, nullptr)}}); });

  // One artist with what is theirs: the albums they are the album artist of, and the
  // songs that credit them, by what they did. A composer or arranger also gets the songs
  // of their compositions and arrangements, not only those whose own tags name them.
  r.add("GET", "/ext/artists/{}", [](ExtCtx& c) {
    const auto& id = c.args[0];
    require_artist(c.db, id);
    const int min = c.min_source();
    json j = {{"artist", artist_rows(c.db, &id)[0]}};

    std::vector<std::string> album_ids;
    {
      auto st = c.db.prepare(
          "SELECT DISTINCT al.id FROM participant p JOIN album al ON al.id = p.entity_id "
          "WHERE p.entity_type = 'album' AND p.role = 'albumartist' AND p.artist_id = ? AND al.missing = 0 "
          "ORDER BY COALESCE(al.release_date, ''), COALESCE(al.sort_name, al.name), al.id");
      st.bind(1, id);
      while (st.step()) album_ids.push_back(st.text(0));
    }
    j["albums"] = albums(c, album_ids);

    // (role, track) in the order the songs came out. The strongest rows of a song or a
    // composition for a role are the ones that count (a manual credit replaces the tag's).
    std::vector<std::pair<std::string, std::vector<std::string>>> by_role;
    {
      static const char* strongest =
          " AND p.source = (SELECT MAX(q.source) FROM participant q WHERE q.entity_type = p.entity_type "
          "AND q.entity_id = p.entity_id AND q.role = p.role)";
      static const char* effective =
          " AND ta.source >= ?2 AND ta.source = (SELECT MAX(x.source) FROM track_arrangement x "
          "WHERE x.track_id = ta.track_id AND x.source >= ?2)";
      auto st = c.db.prepare(std::string(
          "WITH credited(role, track_id) AS ("
          "  SELECT p.role, p.entity_id FROM participant p "
          "  WHERE p.entity_type = 'track' AND p.artist_id = ?1") + strongest +
          "  UNION "
          "  SELECT 'composer', ta.track_id FROM participant p "
          "  JOIN arrangement a ON a.composition_id = p.entity_id "
          "  JOIN track_arrangement ta ON ta.arrangement_id = a.id "
          "  WHERE p.entity_type = 'composition' AND p.role = 'composer' AND p.artist_id = ?1 AND p.source >= ?2" +
          strongest + effective +
          "  UNION "
          "  SELECT 'arranger', ta.track_id FROM participant p "
          "  JOIN track_arrangement ta ON ta.arrangement_id = p.entity_id "
          "  WHERE p.entity_type = 'arrangement' AND p.role = 'arranger' AND p.artist_id = ?1 AND p.source >= ?2" +
          strongest + effective +
          ") SELECT c.role, t.id FROM credited c JOIN track t ON t.id = c.track_id AND t.missing = 0 "
          "JOIN album al ON al.id = t.album_id "
          "ORDER BY c.role, COALESCE(al.release_date, ''), al.name, COALESCE(t.disc_number, 0), "
          "COALESCE(t.track_number, 0), t.path");
      st.bind_all(id, min);
      while (st.step()) {
        if (by_role.empty() || by_role.back().first != st.text(0)) by_role.emplace_back(st.text(0), std::vector<std::string>{});
        by_role.back().second.push_back(st.text(1));
      }
    }
    std::stable_sort(by_role.begin(), by_role.end(),
                     [](const auto& a, const auto& b) { return role_rank(a.first) < role_rank(b.first); });
    json credits = json::array();
    for (const auto& [role, tracks] : by_role) credits.push_back({{"role", role}, {"songs", songs(c, tracks)}});
    j["credits"] = std::move(credits);
    return ok(j);
  });

  // Every artist that has a picture, for tools that fill in the rest.
  r.add("GET", "/ext/artist-images", [](ExtCtx& c) {
    json items = json::array();
    std::vector<std::string> ids;
    {
      auto st = c.db.prepare(
          "SELECT ai.artist_id FROM artist_image ai JOIN artist a ON a.id = ai.artist_id "
          "ORDER BY COALESCE(a.sort_name, a.name)");
      while (st.step()) ids.push_back(st.text(0));
    }
    for (const auto& id : ids) items.push_back(image_json(c.db, id));
    return ok({{"items", std::move(items)}});
  });

  r.add("GET", "/ext/artists/{}/image", [](ExtCtx& c) {
    require_artist(c.db, c.args[0]);
    return ok(image_json(c.db, c.args[0]));
  });

  r.add(
      "PUT", "/ext/artists/{}/image",
      [](ExtCtx& c) {
        const auto& id = c.args[0];
        require_artist(c.db, id);
        const auto& b = c.body();
        if (!b.contains("data") || !b["data"].is_string()) throw bad_request("data (the image, base64) is required");
        auto bytes = crypto::base64_decode(b["data"].get_ref<const std::string&>());
        if (!bytes || bytes->empty()) throw bad_request("data is not base64");
        if (bytes->size() > kMaxBytes) throw bad_request("The image is larger than 10 MB");
        const auto mime = sniff(*bytes);
        if (mime.empty()) throw bad_request("data is not a JPEG, PNG, GIF or WebP image");
        const auto source = opt_text_field(b, "sourceUrl"), license = opt_text_field(b, "license"),
                   credit = opt_text_field(b, "credit");
        c.write([&](db::Connection& w) {
          auto st = w.prepare(
              "INSERT OR REPLACE INTO artist_image (artist_id, mime, data, source_url, license, credit, updated_at) "
              "VALUES (?, ?, ?, ?, ?, ?, ?)");
          st.bind(1, id).bind(2, mime);
          st.bind_blob(3, bytes->data(), bytes->size());
          st.bind(4, source).bind(5, license).bind(6, credit).bind(7, db::now_ms());
          st.run();
        });
        return ok(image_json(c.db, id));
      },
      Access::admin);

  r.add(
      "DELETE", "/ext/artists/{}/image",
      [](ExtCtx& c) {
        require_artist(c.db, c.args[0]);
        c.write([&](db::Connection& w) { w.run("DELETE FROM artist_image WHERE artist_id = ?", c.args[0]); });
        return no_content();
      },
      Access::admin);
}

}  // namespace eos::api::ext
