// getUser, getUsers, createUser, updateUser, deleteUser, changePassword.
// eos has two kinds of user, administrators and the rest; every other role is fixed
// (design: 認証とセキュリティ), so only adminRole is read from requests.
#include "api/subsonic/auth.h"
#include "api/subsonic/router.h"
#include "auth/users.h"

namespace eos::api {
namespace {

Node user_node(Ctx& c, const std::string& username, bool admin) {
  Node n("user");
  n.set("username", username)
      .set("scrobblingEnabled", true)
      .set("adminRole", admin)
      .set("settingsRole", true)
      .set("downloadRole", true)
      .set("uploadRole", false)
      .set("playlistRole", true)
      .set("coverArtRole", true)
      .set("commentRole", false)
      .set("podcastRole", false)
      .set("streamRole", true)
      .set("jukeboxRole", false)
      .set("shareRole", c.svc.share_enabled())
      .set("videoConversionRole", false);
  auto lib = c.db.prepare("SELECT id FROM library ORDER BY id");
  std::vector<Value> ids;
  while (lib.step()) ids.emplace_back(lib.int64(0));
  n.scalars("folder", std::move(ids));
  return n;
}

std::string password_param(Ctx& c) {
  auto password = decode_password(c.require("password"));
  if (!password || password->empty()) throw SubsonicError(err::generic, "Invalid password");
  return *password;
}

auth::User existing_user(Ctx& c, const std::string& username) {
  auto u = auth::find_user(c.db, username);
  if (!u) throw SubsonicError(err::not_found, "User not found");
  return *u;
}

// Runs a write that may refuse to remove the last administrator.
template <class F>
auto guarded_write(Ctx& c, F&& fn) {
  try {
    return c.write(std::forward<F>(fn));
  } catch (const auth::LastAdminError& e) {
    throw SubsonicError(err::generic, "The last administrator cannot be removed or demoted");
  }
}

}  // namespace

void add_user_handlers(HandlerTable& t) {
  t.add("getUser", [](Ctx& c, Node& root) {
    auto name = c.param("username").value_or(c.user.username);
    if (name != c.user.username) c.require_admin();
    auto u = existing_user(c, name);
    root.child(user_node(c, u.username, u.is_admin));
  });

  t.add("getUsers", [](Ctx& c, Node& root) {
    c.require_admin();
    std::vector<Node> users;
    for (const auto& u : auth::list_users(c.db)) users.push_back(user_node(c, u.username, u.is_admin));
    Node n("users");
    n.list("user", std::move(users));
    root.child(std::move(n));
  });

  t.add("createUser", [](Ctx& c, Node&) {
    c.require_admin();
    auto username = c.require("username");
    auto password = password_param(c);
    bool admin = c.bool_param("adminRole", false);
    if (!auth::valid_username(username))
      throw SubsonicError(err::generic, "A username is 1-64 characters from A-Z, a-z, 0-9, '.', '_' and '-'");
    bool created = c.write([&](db::Connection& w) {
      if (auth::find_user(w, username)) return false;
      auth::create_user(w, username, password, admin, c.svc.secret_key);
      return true;
    });
    if (!created) throw SubsonicError(err::generic, "User already exists");
  });

  t.add("updateUser", [](Ctx& c, Node&) {
    c.require_admin();
    auto u = existing_user(c, c.require("username"));
    std::optional<std::string> password;
    if (c.param("password")) password = password_param(c);
    std::optional<bool> admin;
    if (c.param("adminRole")) admin = c.bool_param("adminRole", u.is_admin);
    // The admin flag first: if it is refused, the password stays as it was.
    guarded_write(c, [&](db::Connection& w) {
      if (admin) auth::set_admin(w, u.id, *admin);
      if (password) auth::set_password(w, u.id, *password, c.svc.secret_key);
    });
    if (password) forget_cached_password(u.id);
  });

  t.add("deleteUser", [](Ctx& c, Node&) {
    c.require_admin();
    auto u = existing_user(c, c.require("username"));
    guarded_write(c, [&](db::Connection& w) { auth::delete_user(w, u.id); });
    forget_cached_password(u.id);
    if (c.svc.hub) c.svc.hub->remove_user(u.id);
  });

  t.add("changePassword", [](Ctx& c, Node&) {
    auto name = c.require("username");
    if (name != c.user.username) c.require_admin();
    auto u = existing_user(c, name);
    auto password = password_param(c);
    c.write([&](db::Connection& w) { auth::set_password(w, u.id, password, c.svc.secret_key); });
    forget_cached_password(u.id);
  });
}

}  // namespace eos::api
