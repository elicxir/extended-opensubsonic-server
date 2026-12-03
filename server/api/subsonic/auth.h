#pragma once

#include "api/subsonic/context.h"

namespace eos::api {

// Authenticates a /rest or /ext request (design: 認証とセキュリティ). Throws
// SubsonicError with the OpenSubsonic error code on failure.
//   apiKey (query) or X-Api-Key (header) -> API key
//   u + t + s                            -> token auth (md5(password + salt))
//   u + p                                -> password auth ("enc:" hex allowed)
AuthUser authenticate(const Request& req, Services& svc, db::Connection& conn);

std::string md5_hex(std::string_view data);

// A password as Subsonic sends it: plain, or "enc:" and hex. nullopt for bad hex.
std::optional<std::string> decode_password(std::string_view password);

// Drops the remembered p= check for a user whose password changed or who was deleted.
void forget_cached_password(int64_t user_id);

}  // namespace eos::api
