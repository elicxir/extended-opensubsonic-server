#include <gtest/gtest.h>

#include "auth/users.h"
#include "db/migrate.h"
#include "fixtures.h"

using namespace eos;

TEST(Users, CreateVerifyAndDecrypt) {
  test::TempDir dir;
  db::Connection c(dir.path() / "eos.db");
  db::migrate(c);
  auto key = crypto::random_bytes(32);
  auto u = auth::create_user(c, "alice", "pw-1", true, key);
  EXPECT_TRUE(u.is_admin);
  EXPECT_TRUE(auth::verify_password(c, u.id, "pw-1"));
  EXPECT_FALSE(auth::verify_password(c, u.id, "pw-2"));
  EXPECT_EQ(auth::decrypt_password(c, u.id, key), "pw-1");
  EXPECT_EQ(auth::decrypt_password(c, u.id, crypto::random_bytes(32)), std::nullopt);
  EXPECT_THROW(auth::create_user(c, "alice", "x", false, key), std::invalid_argument);
  EXPECT_THROW(auth::create_user(c, "bad name", "x", false, key), std::invalid_argument);
}

TEST(Users, ApiKeysAreStoredHashedAndRevocable) {
  test::TempDir dir;
  db::Connection c(dir.path() / "eos.db");
  db::migrate(c);
  auto u = auth::create_user(c, "bob", "pw", false, crypto::random_bytes(32));
  auto k = auth::create_api_key(c, u.id, "pi");
  EXPECT_TRUE(k.key.starts_with("eos_"));
  EXPECT_EQ(k.key.size(), 4u + 43u);
  EXPECT_FALSE(c.scalar_int("SELECT 1 FROM api_key WHERE key_hash = ?", k.key));  // not plaintext
  auto owner = auth::lookup_api_key(c, k.key);
  ASSERT_TRUE(owner);
  EXPECT_EQ(owner->key_id, k.id);
  EXPECT_EQ(owner->user.id, u.id);
  EXPECT_EQ(owner->user.username, "bob");
  EXPECT_FALSE(auth::lookup_api_key(c, "eos_wrong"));
  EXPECT_TRUE(auth::revoke_api_key(c, k.id));
  EXPECT_FALSE(auth::revoke_api_key(c, k.id));
  EXPECT_FALSE(auth::lookup_api_key(c, k.key));
}

TEST(Users, AdminFlagKeepsOneAdministrator) {
  test::TempDir dir;
  db::Connection c(dir.path() / "eos.db");
  db::migrate(c);
  auto key = crypto::random_bytes(32);
  auto alice = auth::create_user(c, "alice", "pw", true, key);
  auto bob = auth::create_user(c, "bob", "pw", false, key);
  EXPECT_THROW(auth::set_admin(c, alice.id, false), auth::LastAdminError);
  EXPECT_TRUE(auth::find_user(c, "alice")->is_admin);
  auth::set_admin(c, bob.id, false);  // already not an admin: fine
  auth::set_admin(c, bob.id, true);
  auth::set_admin(c, alice.id, false);  // bob is still one
  EXPECT_FALSE(auth::find_user(c, "alice")->is_admin);
  EXPECT_TRUE(auth::find_user(c, "bob")->is_admin);
}

TEST(Users, DeleteTakesTheirThingsAndKeepsTheirDecisions) {
  test::TempDir dir;
  db::Connection c(dir.path() / "eos.db");
  db::migrate(c);
  auto key = crypto::random_bytes(32);
  auto alice = auth::create_user(c, "alice", "pw", true, key);
  auto bob = auth::create_user(c, "bob", "pw", true, key);
  auto k = auth::create_api_key(c, bob.id, "pi");
  c.run("INSERT INTO device (id, user_id, name) VALUES ('pi', ?, 'Pi')", bob.id);
  c.run("INSERT INTO playlist (id, owner_id, name, created_at, updated_at) VALUES ('pl', ?, 'P', 0, 0)", bob.id);
  c.run("INSERT INTO play_queue (user_id, revision, changed_at) VALUES (?, 1, 0)", bob.id);
  c.run("INSERT INTO suggestion (id, rule, method, fingerprint, payload, score, status, created_at, decided_by) "
        "VALUES ('s', 'r', 'rule', 'f', '{}', 1, 'accepted', 0, ?)",
        bob.id);

  EXPECT_TRUE(auth::delete_user(c, bob.id));
  EXPECT_FALSE(auth::find_user(c, "bob"));
  EXPECT_FALSE(auth::lookup_api_key(c, k.key));
  EXPECT_EQ(c.scalar_int("SELECT COUNT(*) FROM device"), 0);
  EXPECT_EQ(c.scalar_int("SELECT COUNT(*) FROM playlist"), 0);
  EXPECT_EQ(c.scalar_int("SELECT COUNT(*) FROM play_queue"), 0);
  EXPECT_EQ(c.scalar_int("SELECT COUNT(*) FROM suggestion WHERE decided_by IS NULL"), 1);
  EXPECT_FALSE(auth::delete_user(c, bob.id));

  // alice is now the only administrator.
  EXPECT_THROW(auth::delete_user(c, alice.id), auth::LastAdminError);
  EXPECT_TRUE(auth::find_user(c, "alice"));
}
