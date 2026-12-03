#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "api/http.h"
#include "api/subsonic/context.h"

namespace eos::api {

// The address share links start with: share.public_url, or else the address the
// request came to (X-Forwarded-Proto / X-Forwarded-Host only from a trusted proxy).
std::string share_base_url(const Services& svc, const Request& req);

struct ShareRow {
  std::string id, owner, description;
  int64_t owner_id = 0;
  int64_t created = 0;
  std::optional<int64_t> expires, last_visited;
  int64_t visit_count = 0;

  bool expired(int64_t now_ms) const { return expires && *expires <= now_ms; }
};

std::optional<ShareRow> load_share(db::Connection& db, const std::string& id);
// The share's songs in order, without those that are gone or missing.
std::vector<std::string> share_tracks(db::Connection& db, const std::string& share_id);

// Serves the public side of share links, without authentication:
//   GET /share/<id>                    a page that plays the songs
//   GET /share/<id>/<trackId>/stream   the original file (Range works)
//   GET /share/<id>/<trackId>/cover    the song's cover
// A share that does not exist, has expired, or is switched off (share.enabled =
// false) is a 404, as is a song that is not in the share.
class SharePage {
 public:
  explicit SharePage(Services& svc) : svc_(svc) {}
  Response handle(const Request& req);

 private:
  Services& svc_;
};

}  // namespace eos::api
