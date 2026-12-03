#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "api/node.h"
#include "core/source.h"
#include "db/database.h"

namespace eos::api {

// JSON array text for binding id lists: `... IN (SELECT value FROM json_each(?))`.
std::string json_ids(const std::vector<std::string>& ids);

// SQL condition for albums the OpenSubsonic API shows: virtual albums only when
// subsonic.virtual_albums = "show".
std::string visible_album_sql(bool show_virtual, const std::string& alias = "al");

std::string album_cover_id(const std::string& album_id, int64_t updated_ms);
std::string track_cover_id(const std::string& track_id, int64_t updated_ms);
std::string artist_cover_id(const std::string& artist_id, int64_t updated_ms);

// The album chosen to stand for a song (PUT /ext/songs/{id}/main-album), kept as the
// track's field_override "main_album". It is shared by the whole library.
struct MainAlbum {
  std::string id;
  int64_t updated_ms = 0;  // the album's updated_at, for its cover id
};
// The main albums of the tracks in `track_ids` (json_ids text), by track id. A choice
// counts only while the album is still there and the song is on it: its physical album,
// or a virtual album it is linked to (links from `min_source` up, exclusions applied).
std::unordered_map<std::string, MainAlbum> main_albums(db::Connection& db, const std::string& track_ids,
                                                       int min_source = kSourceEstimate);
// Whether the song is on the album (as above): the albums a main album may be.
bool song_on_album(db::Connection& db, const std::string& track_id, const std::string& album_id,
                   int min_source = kSourceEstimate);

// Whether the id names a song of the library, its file there or gone. A song whose file
// is gone keeps its stars, play counts and places in playlists for when it comes back.
bool song_known(db::Connection& db, const std::string& id);
// Whether it is a song that can be played now: known, and its file is there.
bool song_present(db::Connection& db, const std::string& id);

// Loads Child / AlbumID3 / ArtistID3 elements for a list of ids, keeping the order
// (and duplicates) of `ids`. Ids that do not exist are skipped. Missing tracks and
// albums are skipped too.
class Loader {
 public:
  Loader(db::Connection& db, int64_t user_id, bool show_virtual = false)
      : db_(db), user_id_(user_id), show_virtual_(show_virtual) {}

  std::vector<Node> songs(const std::vector<std::string>& ids, const std::string& elem = "song");
  std::vector<Node> albums(const std::vector<std::string>& ids, const std::string& elem = "album");
  std::vector<Node> artists(const std::vector<std::string>& ids, const std::string& elem = "artist");

  std::optional<Node> song(const std::string& id, const std::string& elem = "song");
  std::optional<Node> album(const std::string& id, const std::string& elem = "album");
  std::optional<Node> artist(const std::string& id, const std::string& elem = "artist");

  // Track ids of an album in disc / track / path order. For a virtual album, its
  // member tracks in the album's own order.
  std::vector<std::string> album_track_ids(const std::string& album_id);
  // Album ids where the artist is an album artist, newest first.
  std::vector<std::string> artist_album_ids(const std::string& artist_id);

  // Collects ids from a query whose first column is the id.
  template <class... Args>
  std::vector<std::string> ids(std::string_view sql, const Args&... args) {
    std::vector<std::string> out;
    auto st = db_.prepare(sql);
    st.bind_all(args...);
    while (st.step()) out.push_back(st.text(0));
    return out;
  }

 private:
  db::Connection& db_;
  int64_t user_id_;
  bool show_virtual_;
};

}  // namespace eos::api
