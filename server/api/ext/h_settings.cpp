// Server settings an administrator changes while the server runs.
//   GET   /ext/settings   {"shareEnabled": bool, "sharePublicUrl": string|null}
//   PATCH /ext/settings   {"shareEnabled": bool}  -> the settings after the change
// sharePublicUrl comes from the config file (share.public_url) and is shown only.
#include "api/ext/router.h"

namespace eos::api::ext {
namespace {

json settings_json(const ExtCtx& c) {
  const auto& url = c.svc.cfg.share_public_url;
  return {{"shareEnabled", c.svc.share_enabled()}, {"sharePublicUrl", url.empty() ? json(nullptr) : json(url)}};
}

}  // namespace

void add_settings_routes(ExtRouter& r) {
  r.add("GET", "/ext/settings", [](ExtCtx& c) { return ok(settings_json(c)); }, Access::admin);

  r.add(
      "PATCH", "/ext/settings",
      [](ExtCtx& c) {
        const auto& b = c.body();
        for (const auto& [key, value] : b.items()) {
          if (key == "sharePublicUrl") throw bad_request("sharePublicUrl is set in the config file (share.public_url)");
          if (key != "shareEnabled") throw bad_request("Unknown setting: " + key);
          if (!value.is_boolean()) throw bad_request("shareEnabled must be true or false");
        }
        if (b.contains("shareEnabled")) c.svc.set_share_enabled(b["shareEnabled"].get<bool>());
        return ok(settings_json(c));
      },
      Access::admin);
}

}  // namespace eos::api::ext
