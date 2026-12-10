// /rest (OpenSubsonic) calls. See docs/rest-api.md.
#include "impl.h"
#include "parse.h"

namespace eos::client {
namespace {

using parse::object;

void add_ids(Query& q, const char* key, const std::vector<std::string>& ids) {
  for (const auto& id : ids) q.emplace_back(key, id);
}

void add_opt(Query& q, const char* key, const std::optional<int>& v) {
  if (v) q.emplace_back(key, std::to_string(*v));
}

User user_of(const json& u) {
  return User{parse::get<std::string>(u, "username"), parse::get<bool>(u, "adminRole"),
              parse::get<bool>(u, "shareRole")};
}

Share share_of(const json& s) {
  Share out;
  out.id = parse::get<std::string>(s, "id");
  out.url = parse::get<std::string>(s, "url");
  out.description = parse::get<std::string>(s, "description");
  out.username = parse::get<std::string>(s, "username");
  out.created = parse::get<std::string>(s, "created");
  out.expires = parse::opt<std::string>(s, "expires");
  out.last_visited = parse::opt<std::string>(s, "lastVisited");
  out.visit_count = parse::get<int64_t>(s, "visitCount");
  out.songs = parse::list(s, "entry", parse::song);
  return out;
}

}  // namespace

// ---- system ----

void Api::ping() { impl_->rest("ping"); }

User Api::user() {
  // Subsonic asks for the name; eos answers for the key's owner without it. With an
  // API key the name is not known here, with a token it is.
  Query params;
  const Options& o = impl_->http.options();
  if (o.api_key.empty() && !o.username.empty()) params.emplace_back("username", o.username);
  auto r = impl_->rest("getUser", std::move(params));
  return parsed("getUser", [&] { return user_of(object(r, "user")); });
}

ScanStatus Api::scan_status() {
  auto r = impl_->rest("getScanStatus");
  return parsed("getScanStatus", [&] { return parse::scan_status(object(r, "scanStatus")); });
}

ScanStatus Api::start_scan(bool full) {
  auto r = impl_->rest("startScan", {{"fullScan", full ? "true" : "false"}});
  return parsed("startScan", [&] { return parse::scan_status(object(r, "scanStatus")); });
}

// ---- users ----

std::vector<User> Api::users() {
  auto r = impl_->rest("getUsers");
  return parsed("getUsers", [&] { return parse::list(object(r, "users"), "user", user_of); });
}

void Api::create_user(const std::string& username, const std::string& password, bool admin) {
  impl_->rest("createUser", {{"username", username}, {"password", password}, {"adminRole", admin ? "true" : "false"}});
}

void Api::update_user(const std::string& username, const UserUpdate& u) {
  Query p{{"username", username}};
  if (u.password) p.emplace_back("password", *u.password);
  if (u.admin) p.emplace_back("adminRole", *u.admin ? "true" : "false");
  impl_->rest("updateUser", std::move(p));
}

void Api::delete_user(const std::string& username) { impl_->rest("deleteUser", {{"username", username}}); }

void Api::change_password(const std::string& username, const std::string& password) {
  impl_->rest("changePassword", {{"username", username}, {"password", password}});
}

// ---- share links ----

std::vector<Share> Api::shares() {
  auto r = impl_->rest("getShares");
  return parsed("getShares", [&] { return parse::list(object(r, "shares"), "share", share_of); });
}

Share Api::create_share(const std::vector<std::string>& ids, const std::string& description,
                        std::optional<int64_t> expires_ms) {
  Query p;
  add_ids(p, "id", ids);
  if (!description.empty()) p.emplace_back("description", description);
  if (expires_ms) p.emplace_back("expires", std::to_string(*expires_ms));
  auto r = impl_->rest("createShare", std::move(p));
  auto list = parsed("createShare", [&] { return parse::list(object(r, "shares"), "share", share_of); });
  if (list.empty()) throw Error(Error::Kind::parse, "Unexpected response from createShare: no share");
  return list.front();
}

void Api::update_share(const std::string& id, const ShareUpdate& u) {
  Query p{{"id", id}};
  if (u.description) p.emplace_back("description", *u.description);
  if (u.expires_ms) p.emplace_back("expires", std::to_string(*u.expires_ms));
  impl_->rest("updateShare", std::move(p));
}

void Api::delete_share(const std::string& id) { impl_->rest("deleteShare", {{"id", id}}); }

// ---- browsing ----

Artists Api::artists() {
  auto r = impl_->rest("getArtists");
  return parsed("getArtists", [&] {
    const json& a = object(r, "artists");
    Artists out;
    out.ignored_articles = parse::get<std::string>(a, "ignoredArticles");
    out.index = parse::list(a, "index", [](const json& i) {
      return ArtistIndex{parse::get<std::string>(i, "name"), parse::list(i, "artist", parse::artist)};
    });
    return out;
  });
}

Artist Api::artist(const std::string& id) {
  auto r = impl_->rest("getArtist", {{"id", id}});
  return parsed("getArtist", [&] { return parse::artist(object(r, "artist")); });
}

Album Api::album(const std::string& id) {
  auto r = impl_->rest("getAlbum", {{"id", id}});
  return parsed("getAlbum", [&] { return parse::album(object(r, "album")); });
}

Song Api::song(const std::string& id) {
  auto r = impl_->rest("getSong", {{"id", id}});
  return parsed("getSong", [&] { return parse::song(object(r, "song")); });
}

std::vector<Genre> Api::genres() {
  auto r = impl_->rest("getGenres");
  return parsed("getGenres", [&] { return parse::list(object(r, "genres"), "genre", parse::genre); });
}

std::vector<Album> Api::album_list(const AlbumListQuery& q) {
  Query p{{"type", q.type}, {"size", std::to_string(q.size)}, {"offset", std::to_string(q.offset)}};
  add_opt(p, "fromYear", q.from_year);
  add_opt(p, "toYear", q.to_year);
  if (!q.genre.empty()) p.emplace_back("genre", q.genre);
  auto r = impl_->rest("getAlbumList2", std::move(p));
  return parsed("getAlbumList2", [&] { return parse::list(object(r, "albumList2"), "album", parse::album); });
}

std::vector<Song> Api::random_songs(const RandomSongsQuery& q) {
  Query p{{"size", std::to_string(q.size)}};
  if (!q.genre.empty()) p.emplace_back("genre", q.genre);
  add_opt(p, "fromYear", q.from_year);
  add_opt(p, "toYear", q.to_year);
  auto r = impl_->rest("getRandomSongs", std::move(p));
  return parsed("getRandomSongs", [&] { return parse::list(object(r, "randomSongs"), "song", parse::song); });
}

SearchResult Api::starred() {
  auto r = impl_->rest("getStarred2");
  return parsed("getStarred2", [&] { return parse::search_result(object(r, "starred2")); });
}

SearchResult Api::search(const SearchQuery& q) {
  auto r = impl_->rest("search3", {{"query", q.query},
                                   {"artistCount", std::to_string(q.artist_count)},
                                   {"artistOffset", std::to_string(q.artist_offset)},
                                   {"albumCount", std::to_string(q.album_count)},
                                   {"albumOffset", std::to_string(q.album_offset)},
                                   {"songCount", std::to_string(q.song_count)},
                                   {"songOffset", std::to_string(q.song_offset)}});
  return parsed("search3", [&] { return parse::search_result(object(r, "searchResult3")); });
}

// ---- stars, ratings, play counts ----

void Api::star(const std::vector<std::string>& ids) {
  if (ids.empty()) return;
  Query p;
  add_ids(p, "id", ids);
  impl_->rest("star", std::move(p));
}

void Api::unstar(const std::vector<std::string>& ids) {
  if (ids.empty()) return;
  Query p;
  add_ids(p, "id", ids);
  impl_->rest("unstar", std::move(p));
}

void Api::set_rating(const std::string& id, int rating) {
  impl_->rest("setRating", {{"id", id}, {"rating", std::to_string(rating)}});
}

void Api::scrobble(const std::string& song_id, std::optional<int64_t> time_ms) {
  Query p{{"id", song_id}, {"submission", "true"}};
  if (time_ms) p.emplace_back("time", std::to_string(*time_ms));
  impl_->rest("scrobble", std::move(p));
}

// ---- playlists ----

std::vector<Playlist> Api::playlists() {
  auto r = impl_->rest("getPlaylists");
  return parsed("getPlaylists", [&] { return parse::list(object(r, "playlists"), "playlist", parse::playlist); });
}

Playlist Api::playlist(const std::string& id) {
  auto r = impl_->rest("getPlaylist", {{"id", id}});
  return parsed("getPlaylist", [&] { return parse::playlist(object(r, "playlist")); });
}

Playlist Api::create_playlist(const std::string& name, const std::vector<std::string>& song_ids) {
  Query p{{"name", name}};
  add_ids(p, "songId", song_ids);
  auto r = impl_->rest("createPlaylist", std::move(p));
  return parsed("createPlaylist", [&] { return parse::playlist(object(r, "playlist")); });
}

void Api::update_playlist(const std::string& id, const PlaylistUpdate& u) {
  Query p{{"playlistId", id}};
  if (u.name) p.emplace_back("name", *u.name);
  if (u.comment) p.emplace_back("comment", *u.comment);
  if (u.is_public) p.emplace_back("public", *u.is_public ? "true" : "false");
  add_ids(p, "songIdToAdd", u.add_song_ids);
  for (int i : u.remove_indexes) p.emplace_back("songIndexToRemove", std::to_string(i));
  impl_->rest("updatePlaylist", std::move(p));
}

void Api::delete_playlist(const std::string& id) { impl_->rest("deletePlaylist", {{"id", id}}); }

// ---- play queue ----

// Both try the index-based calls (OpenSubsonic's indexBasedQueue) first. A server
// without them (an older Navidrome) has only the calls by song id; a failure other than
// "unreachable" or "not allowed" is taken to mean that.
namespace {
bool try_older(const Error& e) { return !e.offline() && !e.unauthorized() && !e.forbidden(); }
}  // namespace

PlayQueue Api::play_queue() {
  try {
    auto r = impl_->rest("getPlayQueueByIndex");
    return parsed("getPlayQueueByIndex", [&] { return parse::play_queue(object(r, "playQueueByIndex")); });
  } catch (const Error& e) {
    if (!try_older(e)) throw;
  }
  auto r = impl_->rest("getPlayQueue");
  // No queue saved: no playQueue at all.
  if (!r.contains("playQueue")) return {};
  return parsed("getPlayQueue", [&] { return parse::play_queue(object(r, "playQueue")); });
}

void Api::save_play_queue(const std::vector<std::string>& song_ids, int current_index, int64_t position_ms) {
  Query p;
  add_ids(p, "id", song_ids);
  if (!song_ids.empty()) {
    p.emplace_back("currentIndex", std::to_string(current_index));
    p.emplace_back("position", std::to_string(position_ms));
  }
  try {
    impl_->rest("savePlayQueueByIndex", p);
    return;
  } catch (const Error& e) {
    if (!try_older(e)) throw;
  }
  Query older;
  add_ids(older, "id", song_ids);
  if (current_index >= 0 && static_cast<size_t>(current_index) < song_ids.size()) {
    older.emplace_back("current", song_ids[static_cast<size_t>(current_index)]);
    older.emplace_back("position", std::to_string(position_ms));
  }
  impl_->rest("savePlayQueue", std::move(older));
}

// ---- media ----

std::string Api::stream_url(const std::string& song_id, const StreamOptions& o) const {
  Query p{{"id", song_id}};
  if (!o.format.empty()) p.emplace_back("format", o.format);
  if (o.max_bit_rate > 0) p.emplace_back("maxBitRate", std::to_string(o.max_bit_rate));
  if (o.time_offset > 0) p.emplace_back("timeOffset", std::to_string(o.time_offset));
  return impl_->http.url("/rest/stream", impl_->media_query(std::move(p)));
}

std::string Api::download_url(const std::string& song_id) const {
  return impl_->http.url("/rest/download", impl_->media_query({{"id", song_id}}));
}

std::string Api::cover_art_url(const std::string& cover_art_id, int size) const {
  Query p{{"id", cover_art_id}};
  if (size > 0) p.emplace_back("size", std::to_string(size));
  return impl_->http.url("/rest/getCoverArt", impl_->media_query(std::move(p)));
}

Bytes Api::cover_art(const std::string& cover_art_id, int size) {
  Query p{{"id", cover_art_id}, {"f", "json"}};
  if (size > 0) p.emplace_back("size", std::to_string(size));
  // A plain server wants the version and client name on every call, and the token
  // in the query (an API key travels in the header).
  p.emplace_back("v", "1.16.1");
  p.emplace_back("c", impl_->http.options().client_name);
  impl_->add_token(p);
  auto res = impl_->http.send("GET", "/rest/getCoverArt", p);
  // Errors arrive as a Subsonic response (HTTP 200), the picture as image/*.
  if (res.content_type.starts_with("image/") && res.status == 200) return {std::move(res.body), res.content_type};
  auto doc = json::parse(res.body, nullptr, false);
  if (doc.is_object() && doc.contains("subsonic-response")) {
    const json& e = object(doc["subsonic-response"], "error");
    throw Error(Error::Kind::subsonic, parse::get<std::string>(e, "message", "Request failed"), res.status,
                parse::get<int>(e, "code", 0));
  }
  throw Error(Error::Kind::http, "HTTP " + std::to_string(res.status) + " from /rest/getCoverArt", res.status);
}

}  // namespace eos::client
