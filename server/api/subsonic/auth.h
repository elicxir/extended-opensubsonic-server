#pragma once

#include "api/subsonic/context.h"

namespace eos::api {

// Authenticates a /rest or /ext request (design: 認証とセキュリティ). Throws
// SubsonicError with the OpenSubsonic error code on failure.
//   apiKey (query) or X-Api-Key (header) -> API key
//   u + t + s                            -> token auth (md5(password + salt))
//   u + p                                -> password auth ("enc:" hex allowed)
AuthUser authenticate(const Request& req, Services& svc, db::Connection& conn);

// Thrown by authenticate() when the address or the user name has failed too often.
struct TooManyAttempts : SubsonicError {
  using SubsonicError::SubsonicError;
};
inline constexpr const char* kTooManyAttempts = "Too many failed attempts; try again later";

// One attempt to sign in, counted against the client's address and, when a user name is
// given, against that name too (Services::limiter). Addresses in auth.rate_limit_exempt
// are never counted or blocked.
class SignInAttempt {
 public:
  SignInAttempt(Services& svc, const Request& req, const std::optional<std::string>& username);
  const std::string& ip() const { return ip_; }
  bool blocked();    // too many failures lately: refuse without checking the credentials
  void failed();     // the credentials were wrong
  void succeeded();  // forgets earlier failures

 private:
  Services& svc_;
  std::string ip_, ip_key_, user_key_;
  bool exempt_;
};

std::string md5_hex(std::string_view data);

// A password as Subsonic sends it: plain, or "enc:" and hex. nullopt for bad hex.
std::optional<std::string> decode_password(std::string_view password);

// Drops the remembered p= check for a user whose password changed or who was deleted.
void forget_cached_password(int64_t user_id);

}  // namespace eos::api
