#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/source.h"
#include "db/database.h"
#include "scanner/track_info.h"

namespace eos::scanner {

void upsert_artist(db::Connection& c, const Person& p);

// People known by name only (typed in, or named by a proposal), in the order given.
std::vector<Person> people_named(const std::vector<std::string>& names);

// What becomes of an artist the library already has when someone is credited under
// that name again.
enum class KnownArtist {
  update,  // takes the spelling, sort name and MusicBrainz id given now (tags, manual edits)
  keep,    // stays as it is: the name given now may be spelled differently (proposals)
};

// Credits `people` with `role` on an entity, in order, making the artists that are new.
// Rows already there for the same person and source stay.
void insert_participants(db::Connection& c, const char* entity_type, const std::string& entity_id,
                         const char* role, const std::vector<Person>& people, int source = kSourceTag,
                         const std::optional<std::string>& suggestion_id = std::nullopt,
                         KnownArtist known = KnownArtist::update);

// Tag-derived custom data of one track (design: データモデル / スキャナ). Replaces the
// track's source = 2 rows for works, composition/arrangement and virtual albums.
// Manual (3) and accepted-estimate (1) rows are never touched.
void write_track_custom(db::Connection& c, const Config& cfg, const TrackInfo& ti,
                        const std::string& track_id, int64_t library_id, int64_t now);

// Folders of physical albums from the album-level folder tag, merged over every live
// track of the album.
void update_album_folders(db::Connection& c, const Config& cfg, const std::set<std::string>& album_ids);

// Recomputes virtual album aggregates and removes tag-made rows nothing refers to.
void finish_custom(db::Connection& c, int64_t now);

// Ids used for tag-made entities, stable across scans.
std::string title_key_id(const std::string& name);
std::string folder_key(const std::vector<std::string>& segments);
std::string composition_id(const std::string& work, const std::string& mbz_work_id,
                           const std::vector<Person>& composers);

}  // namespace eos::scanner
