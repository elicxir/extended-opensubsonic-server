// Calls a real eosd (started by live.sh with a three-song library: Album A with
// "Opening" and "Battle", Album B with a piano version of the same composition).
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <cstdlib>
#include <thread>

#include "eos/client/api.h"
#include "eos/client/player.h"
#include "eos/client/sync.h"
#include "fake_output.h"

using namespace eos::client;
using eos::client::test::FakeOutput;

namespace {

std::string env(const char* name) {
  const char* v = std::getenv(name);
  return v ? v : "";
}

class Live : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    if (env("EOS_TEST_URL").empty()) return;
    server.base_url = env("EOS_TEST_URL");
    server.client_name = "libeos-test";
    auto login = Api::login(server, env("EOS_TEST_USER"), env("EOS_TEST_PASSWORD"), "live-test");
    ASSERT_FALSE(login.key.empty());
    EXPECT_TRUE(login.admin);
    server.api_key = login.key;
  }
  void SetUp() override {
    if (env("EOS_TEST_URL").empty()) GTEST_SKIP() << "EOS_TEST_URL is not set";
    ASSERT_FALSE(server.api_key.empty()) << "login failed";
  }

  Api api{server};

  Song find_song(const std::string& title) {
    for (auto& s : api.search({.query = "", .song_count = 100}).songs)
      if (s.title == title) return s;
    ADD_FAILURE() << "no song " << title;
    return {};
  }

  static inline Options server;
};

TEST_F(Live, PingUserInfo) {
  api.ping();
  auto u = api.user();
  EXPECT_EQ(u.username, "alice");
  EXPECT_TRUE(u.admin);
  auto info = api.info();
  EXPECT_EQ(info.api_version, 1);
  EXPECT_FALSE(info.server_version.empty());
  EXPECT_FALSE(info.features.empty());
  EXPECT_FALSE(api.scan_status().scanning);
  auto scan = api.ext_scan_status();
  EXPECT_EQ(scan.phase, "idle");
  ASSERT_TRUE(scan.last);  // eosd scans once more when it starts, so nothing was added
  EXPECT_FALSE(scan.last->kind.empty());
  EXPECT_TRUE(scan.last->finished_at);
  EXPECT_EQ(scan.last->errors, 0);
}

TEST_F(Live, WrongKeyAndWrongPassword) {
  Options bad = server;
  bad.api_key = "nope";
  try {
    Api(bad).ping();
    FAIL();
  } catch (const Error& e) {
    EXPECT_EQ(e.kind(), Error::Kind::subsonic);
    EXPECT_EQ(e.subsonic_code(), 44);
    EXPECT_TRUE(e.unauthorized());
  }
  try {
    Api(bad).info();
    FAIL();
  } catch (const Error& e) {
    EXPECT_EQ(e.kind(), Error::Kind::ext);
    EXPECT_EQ(e.http_status(), 401);
    EXPECT_EQ(e.ext_code(), "unauthorized");
    EXPECT_TRUE(e.unauthorized());
  }
  try {
    Api::login(server, "alice", "wrong", "x");
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.unauthorized());
  }
}

TEST_F(Live, Browse) {
  auto artists = api.artists();
  std::vector<std::string> names;
  for (auto& i : artists.index)
    for (auto& a : i.artists) names.push_back(a.name);
  std::sort(names.begin(), names.end());
  EXPECT_EQ(names, (std::vector<std::string>{"Alice", "The Erin Band"}));

  auto albums = api.album_list({.type = "alphabeticalByName", .size = 50});
  ASSERT_EQ(albums.size(), 2u);
  EXPECT_EQ(albums[0].name, "Album A");
  EXPECT_EQ(albums[0].song_count, 2);
  EXPECT_EQ(albums[0].year, 2020);
  ASSERT_FALSE(albums[0].artists.empty());

  auto artist = api.artist(albums[0].artists[0].id);
  EXPECT_EQ(artist.name, "Alice");
  ASSERT_EQ(artist.albums.size(), 1u);

  auto album = api.album(albums[0].id);
  ASSERT_EQ(album.songs.size(), 2u);
  const Song& s = album.songs[0];
  EXPECT_EQ(s.title, "Opening");
  EXPECT_EQ(s.track, 1);
  EXPECT_EQ(s.album_id, album.id);
  EXPECT_EQ(s.suffix, "flac");
  EXPECT_EQ(s.duration, 2);
  EXPECT_EQ(s.display_composer, "Carol");
  ASSERT_TRUE(s.replay_gain);
  EXPECT_DOUBLE_EQ(*s.replay_gain->track_gain, -6.5);
  EXPECT_EQ(album.songs[1].artists.size(), 2u);

  EXPECT_EQ(api.song(s.id).title, "Opening");
  auto genres = api.genres();
  EXPECT_EQ(genres.size(), 2u);
  EXPECT_FALSE(genres[0].name.empty());
  EXPECT_EQ(api.random_songs({.size = 10}).size(), 3u);

  try {
    api.album("does-not-exist");
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.not_found());
    EXPECT_EQ(e.subsonic_code(), 70);
  }
}

TEST_F(Live, SearchWithJapaneseAndSymbols) {
  auto r = api.search({.query = "メインテーマ"});
  ASSERT_EQ(r.songs.size(), 1u);
  EXPECT_EQ(r.songs[0].title, "メインテーマ (Piano)");
  auto band = api.search({.query = "erin band"});  // every word must match
  ASSERT_EQ(band.albums.size(), 1u);
  EXPECT_EQ(band.albums[0].name, "Album B");
  EXPECT_EQ(band.artists.size(), 1u);
  EXPECT_EQ(api.search({.query = "", .song_count = 100}).songs.size(), 3u);
  // Characters that would break an unescaped form body.
  EXPECT_TRUE(api.search({.query = "a&b=c%+d"}).songs.empty());
}

TEST_F(Live, StarRateScrobble) {
  auto s = find_song("Battle");
  api.star({s.id, s.album_id});
  auto starred = api.starred();
  ASSERT_EQ(starred.songs.size(), 1u);
  EXPECT_EQ(starred.songs[0].id, s.id);
  EXPECT_EQ(starred.albums.size(), 1u);
  api.unstar({s.id, s.album_id});
  EXPECT_TRUE(api.starred().songs.empty());

  api.set_rating(s.id, 5);
  EXPECT_EQ(api.song(s.id).user_rating, 5);
  api.set_rating(s.id, 0);
  EXPECT_FALSE(api.song(s.id).user_rating);

  auto before = api.song(s.id).play_count;
  api.scrobble(s.id);
  api.scrobble(s.id, 1'700'000'000'000);
  auto after = api.song(s.id);
  EXPECT_EQ(after.play_count, before + 2);
  EXPECT_TRUE(after.played);
}

TEST_F(Live, Playlists) {
  auto a = find_song("Opening"), b = find_song("Battle");
  auto p = api.create_playlist("プレイリスト 1", {a.id, b.id});
  EXPECT_EQ(p.name, "プレイリスト 1");
  ASSERT_EQ(p.songs.size(), 2u);
  EXPECT_EQ(p.owner, "alice");

  api.update_playlist(p.id, {.name = "Renamed", .comment = "c", .is_public = true, .add_song_ids = {a.id},
                             .remove_indexes = {0}});
  auto got = api.playlist(p.id);
  EXPECT_EQ(got.name, "Renamed");
  EXPECT_EQ(got.comment, "c");
  EXPECT_TRUE(got.is_public);
  ASSERT_EQ(got.songs.size(), 2u);
  EXPECT_EQ(got.songs[0].id, b.id);
  EXPECT_EQ(got.songs[1].id, a.id);

  auto all = api.playlists();
  ASSERT_EQ(all.size(), 1u);
  EXPECT_EQ(all[0].song_count, 2);
  api.delete_playlist(p.id);
  EXPECT_TRUE(api.playlists().empty());
  EXPECT_THROW(api.playlist(p.id), Error);
}

TEST_F(Live, PlayQueue) {
  auto a = find_song("Opening"), b = find_song("Battle");
  api.save_play_queue({a.id, b.id, a.id}, 1, 4200);
  auto q = api.play_queue();
  ASSERT_EQ(q.songs.size(), 3u);
  EXPECT_EQ(q.current_index, 1);
  EXPECT_EQ(q.current, b.id);
  EXPECT_EQ(q.position_ms, 4200);
  EXPECT_EQ(q.changed_by, "libeos-test");
  api.save_play_queue({});
  EXPECT_TRUE(api.play_queue().songs.empty());
}

TEST_F(Live, ManyIdsFitInOneRequest) {
  auto a = find_song("Opening");
  std::vector<std::string> ids(3000, a.id);
  api.save_play_queue(ids, 2999, 0);
  auto q = api.play_queue();
  EXPECT_EQ(q.songs.size(), 3000u);
  EXPECT_EQ(q.current_index, 2999);
  api.save_play_queue({});
}

TEST_F(Live, CoverArtAndMediaUrls) {
  auto s = find_song("Opening");
  auto art = api.cover_art(s.cover_art);
  EXPECT_TRUE(art.content_type.starts_with("image/"));
  EXPECT_GT(art.data.size(), 50u);
  auto small = api.cover_art(s.cover_art, 32);
  EXPECT_FALSE(small.data.empty());
  try {
    api.cover_art("al-missing_0");
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.not_found()) << e.what();
  }
  EXPECT_NE(api.stream_url(s.id).find("/rest/stream?id=" + s.id), std::string::npos);
}

TEST_F(Live, ExtFoldersAlbumsTitles) {
  auto folders = api.folders();
  ASSERT_EQ(folders.size(), 2u);
  const Folder* root = nullptr;
  const Folder* child = nullptr;
  for (auto& f : folders) (f.parent_id ? child : root) = &f;
  ASSERT_TRUE(root && child);
  EXPECT_EQ(root->name, "Soundtracks");
  EXPECT_EQ(child->name, "Series A");
  EXPECT_EQ(child->parent_id, root->id);
  EXPECT_EQ(root->child_count, 1);
  EXPECT_EQ(child->provenance, "tag");

  auto detail = api.folder(root->id);
  ASSERT_EQ(detail.children.size(), 1u);
  auto leaf = api.folder(child->id);
  ASSERT_EQ(leaf.albums.size(), 1u);
  EXPECT_EQ(leaf.albums[0].name, "Album A");
  EXPECT_EQ(leaf.albums[0].kind, "physical");

  auto all = api.ext_albums();
  EXPECT_EQ(all.total, 3);
  auto virt = api.ext_albums("virtual");
  ASSERT_EQ(virt.items.size(), 1u);
  EXPECT_EQ(virt.items[0].name, "Best Of");
  auto paged = api.ext_albums("all", {.limit = 1, .offset = 1});
  EXPECT_EQ(paged.items.size(), 1u);
  EXPECT_EQ(paged.total, 3);

  auto best = api.ext_album(virt.items[0].id);
  EXPECT_EQ(best.album.kind, "virtual");
  ASSERT_EQ(best.album.songs.size(), 1u);
  EXPECT_EQ(best.album.songs[0].title, "Opening");
  EXPECT_EQ(best.album.songs[0].virtual_album_ids, (std::vector<std::string>{best.album.id}));
  ASSERT_EQ(best.parent_albums.size(), 1u);
  EXPECT_EQ(best.parent_albums[0].name, "Album A");

  auto physical = api.ext_album(leaf.albums[0].id);
  EXPECT_EQ(physical.folder_ids, (std::vector<std::string>{child->id}));
  ASSERT_EQ(physical.virtual_albums.size(), 1u);

  auto titles = api.titles();
  ASSERT_EQ(titles.items.size(), 1u);
  EXPECT_EQ(titles.items[0].name, "Game Z");
  EXPECT_EQ(titles.items[0].song_count, 2);
  EXPECT_TRUE(api.titles("nothing").items.empty());
  auto title = api.title(titles.items[0].id);
  EXPECT_EQ(title.songs.size(), 2u);
  EXPECT_EQ(title.albums.size(), 1u);

  auto groups = api.album_titles(leaf.albums[0].id);
  ASSERT_EQ(groups.size(), 1u);
  ASSERT_TRUE(groups[0].title);
  EXPECT_EQ(groups[0].title->name, "Game Z");
  EXPECT_EQ(groups[0].songs.size(), 2u);
  auto no_title = api.album_titles(api.search({.query = "erin band"}).albums.at(0).id);
  ASSERT_EQ(no_title.size(), 1u);
  EXPECT_FALSE(no_title[0].title);

  try {
    api.folder("missing");
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.not_found());
    EXPECT_EQ(e.ext_code(), "not_found");
  }
}

TEST_F(Live, MainAlbum) {
  auto opening = api.ext_song(find_song("Opening").id);  // on Album A and the virtual "Best Of"
  auto other = find_song("メインテーマ (Piano)");  // on Album B only
  ASSERT_EQ(opening.virtual_album_ids.size(), 1u);
  const auto best = opening.virtual_album_ids[0];
  EXPECT_FALSE(api.ext_song(opening.id).main_album_id);

  // A virtual album: the song now shows its cover, in /ext and /rest alike.
  auto set = api.set_main_album(opening.id, best);
  EXPECT_EQ(set.main_album_id, best);
  EXPECT_EQ(set.album_id, opening.album_id);  // still the physical album
  EXPECT_TRUE(set.cover_art.starts_with("al-" + best + "_")) << set.cover_art;
  EXPECT_EQ(api.ext_song(opening.id).main_album_id, best);
  EXPECT_EQ(api.song(opening.id).cover_art, set.cover_art);
  EXPECT_FALSE(api.song(opening.id).main_album_id);  // /rest has no /ext fields
  EXPECT_FALSE(api.cover_art(set.cover_art).data.empty());
  EXPECT_EQ(api.song_detail(opening.id).song.main_album_id, best);

  // Its own physical album is allowed too; an album the song is not on is not.
  EXPECT_EQ(api.set_main_album(opening.id, opening.album_id).main_album_id, opening.album_id);
  try {
    api.set_main_album(opening.id, other.album_id);
    FAIL();
  } catch (const Error& e) {
    EXPECT_EQ(e.http_status(), 409);
    EXPECT_EQ(e.ext_code(), "conflict");
  }
  try {
    api.set_main_album(opening.id, "no-such-album");
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.not_found()) << e.what();
  }

  // Shared by the library, so only administrators change it.
  auto login = Api::login(server, env("EOS_TEST_USER2"), env("EOS_TEST_PASSWORD2"), "bob-main-album");
  Options o = server;
  o.api_key = login.key;
  Api bob(o);
  EXPECT_EQ(bob.ext_song(opening.id).main_album_id, opening.album_id);
  try {
    bob.clear_main_album(opening.id);
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.forbidden());
  }

  auto cleared = api.clear_main_album(opening.id);
  EXPECT_FALSE(cleared.main_album_id);
  EXPECT_EQ(cleared.cover_art, opening.cover_art);
}

TEST_F(Live, ExtCompositionsVersionsSearchPreferred) {
  auto comps = api.compositions("main");
  ASSERT_EQ(comps.items.size(), 1u);
  const auto& comp = comps.items[0];
  EXPECT_EQ(comp.name, "Main Theme");
  EXPECT_EQ(comp.provenance, "tag");

  auto detail = api.composition(comp.id);
  ASSERT_EQ(detail.arrangements.size(), 2u);
  EXPECT_TRUE(detail.arrangements[0].arrangement.is_implicit);
  EXPECT_FALSE(detail.arrangements[0].arrangement.name);
  EXPECT_EQ(detail.arrangements[1].arrangement.name, "Piano Ver.");
  EXPECT_EQ(detail.arrangements[1].arrangement.kind, "piano");
  ASSERT_EQ(detail.arrangements[1].songs.size(), 1u);

  auto opening = find_song("Opening");
  auto ext = api.ext_song(opening.id);
  EXPECT_EQ(ext.composition_id, comp.id);
  EXPECT_EQ(ext.arrangement_provenance, "tag");
  EXPECT_EQ(ext.title_ids.size(), 1u);

  auto versions = api.song_versions(opening.id);
  EXPECT_EQ(versions.song.id, opening.id);
  ASSERT_TRUE(versions.composition);
  EXPECT_EQ(versions.composition->id, comp.id);
  ASSERT_EQ(versions.arrangements.size(), 1u);
  EXPECT_EQ(versions.arrangements[0].songs[0].title, "メインテーマ (Piano)");
  EXPECT_TRUE(versions.performances.empty());

  auto song_detail = api.song_detail(opening.id);
  EXPECT_EQ(song_detail.song.id, opening.id);
  ASSERT_TRUE(song_detail.composition && song_detail.arrangement && song_detail.arrangement_link);
  EXPECT_EQ(song_detail.composition->id, comp.id);
  EXPECT_TRUE(song_detail.arrangement->is_implicit);
  EXPECT_EQ(song_detail.arrangement_link->provenance, "tag");
  EXPECT_EQ(song_detail.album.id, opening.album_id);
  EXPECT_EQ(song_detail.titles.size(), 1u);
  EXPECT_FALSE(song_detail.file.path.empty());
  EXPECT_GT(song_detail.file.size, 0);
  EXPECT_FALSE(song_detail.tags.empty());

  auto found = api.ext_search("main theme");
  ASSERT_EQ(found.compositions.size(), 1u);
  EXPECT_EQ(found.compositions[0].songs.size(), 2u);
  auto game = api.ext_search("Game Z");
  ASSERT_EQ(game.titles.size(), 1u);
  EXPECT_EQ(game.titles[0].song_count, 2);

  EXPECT_TRUE(api.preferred().empty());
  api.set_preferred(comp.id, opening.id);
  auto pref = api.preferred();
  ASSERT_EQ(pref.size(), 1u);
  EXPECT_EQ(pref[0].composition_id, comp.id);
  EXPECT_EQ(pref[0].song_id, opening.id);
  api.clear_preferred(comp.id);
  EXPECT_TRUE(api.preferred().empty());
}

TEST_F(Live, Graph) {
  auto opening = find_song("Opening");
  auto node = [](const Graph& g, const std::string& type, const std::string& label) -> const GraphNode* {
    for (const auto& n : g.nodes)
      if (n.type == type && n.label == label) return &n;
    return nullptr;
  };

  // Two steps: the composition and the title, then the songs they hold.
  auto g = api.graph({.seed = "song:" + opening.id});
  EXPECT_EQ(g.seed, "song:" + opening.id);
  EXPECT_EQ(g.depth, 2);
  EXPECT_FALSE(g.truncated);
  ASSERT_EQ(g.nodes.size(), 5u);  // Opening, Main Theme, Game Z, the piano version, Battle
  EXPECT_EQ(g.nodes[0].id, "song:" + opening.id);
  EXPECT_EQ(g.nodes[0].distance, 0);
  ASSERT_TRUE(g.nodes[0].song);
  EXPECT_EQ(g.nodes[0].song->title, "Opening");
  auto* comp = node(g, "composition", "Main Theme");
  ASSERT_NE(comp, nullptr);
  ASSERT_TRUE(comp->composition);
  EXPECT_EQ(comp->distance, 1);
  EXPECT_EQ(comp->degree, 2);
  EXPECT_TRUE(comp->expanded);
  auto* game = node(g, "title", "Game Z");
  ASSERT_NE(game, nullptr);
  ASSERT_TRUE(game->title);
  auto* piano = node(g, "song", "メインテーマ (Piano)");
  ASSERT_NE(piano, nullptr);
  EXPECT_EQ(piano->distance, 2);
  ASSERT_EQ(g.edges.size(), 4u);
  int performances = 0;
  for (const auto& e : g.edges) {
    if (e.type != "performance") continue;
    ++performances;
    EXPECT_EQ(e.to, comp->id);
    EXPECT_EQ(e.provenance, "tag");
    if (e.from == piano->id) {
      EXPECT_FALSE(e.is_original);
      EXPECT_EQ(e.arrangement_name, "Piano Ver.");
    } else {
      EXPECT_TRUE(e.is_original);
    }
  }
  EXPECT_EQ(performances, 2);

  // One step, composers only: the composer node, not opened.
  auto people = api.graph({.seed = g.nodes[0].id, .depth = 1, .include = {"artist"}, .roles = {"composer"}});
  auto* carol = node(people, "artist", "Carol");
  ASSERT_NE(carol, nullptr);
  ASSERT_TRUE(carol->artist);
  for (const auto& e : people.edges) {
    EXPECT_EQ(e.type, "credit");
    EXPECT_EQ(e.role, "composer");
  }

  // A small limit cuts the walk.
  EXPECT_TRUE(api.graph({.seed = "song:" + opening.id, .limit = 2}).truncated);

  try {
    api.graph({.seed = "song:missing"});
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.not_found());
  }
  try {
    api.graph({.seed = "nonsense"});
    FAIL();
  } catch (const Error& e) {
    EXPECT_EQ(e.http_status(), 400);
  }
}

TEST_F(Live, GraphSimilar) {
  auto opening = find_song("Opening"), battle = find_song("Battle"), piano = find_song("メインテーマ (Piano)");
  const GraphQuery q{.seed = "song:" + opening.id, .include = {"similar"}};
  try {
    api.graph(q);  // nothing stored yet
    FAIL();
  } catch (const Error& e) {
    EXPECT_EQ(e.http_status(), 400);
  }

  // Store a similarity through the raw door (what audio-embed does), then read it as edges.
  api.ext_request("PUT", "/ext/similarity/audio_embed", {},
                  R"({"model": "live-test", "pairs": [[")" + opening.id + R"(", ")" + battle.id + R"(", 0.9], [")" +
                      opening.id + R"(", ")" + piano.id + R"(", 0.8]]})");
  auto g = api.graph(q);
  ASSERT_EQ(g.nodes.size(), 2u);  // Battle is on the same album
  EXPECT_EQ(g.nodes[1].id, "song:" + piano.id);
  ASSERT_EQ(g.edges.size(), 1u);
  EXPECT_EQ(g.edges[0].type, "similar");
  EXPECT_EQ(g.edges[0].kind, "audio_embed");
  EXPECT_DOUBLE_EQ(*g.edges[0].score, 0.8);

  auto all = q;
  all.similar_other_albums = false;
  g = api.graph(all);
  ASSERT_EQ(g.nodes.size(), 3u);
  EXPECT_EQ(g.nodes[1].id, "song:" + battle.id);  // best first
  all.similar_min_score = 0.85;
  EXPECT_EQ(api.graph(all).nodes.size(), 2u);
  all.similar_min_score.reset();
  all.similar_k = 1;
  EXPECT_EQ(api.graph(all).nodes.size(), 2u);
  all.similar_kind = "audio_match";
  EXPECT_THROW(api.graph(all), Error);

  EXPECT_EQ(api.ext_request("DELETE", "/ext/similarity/audio_embed"), "");
}

TEST_F(Live, ApiKeysAndRawRequests) {
  auto created = api.create_api_key("second device");
  EXPECT_FALSE(created.key.empty());
  Options other = server;
  other.api_key = created.key;
  Api(other).ping();

  auto keys = api.api_keys();
  EXPECT_GE(keys.size(), 2u);
  api.revoke_api_key(created.id);
  EXPECT_THROW(Api(other).ping(), Error);
  for (auto& k : api.api_keys())
    if (k.id == created.id) EXPECT_TRUE(k.revoked);

  // An edit through the raw door: create a title, then delete it.
  auto body = api.ext_request("POST", "/ext/titles", {}, R"({"name": "Raw Title"})");
  EXPECT_NE(body.find("Raw Title"), std::string::npos);
  auto titles = api.titles("raw title");
  ASSERT_EQ(titles.items.size(), 1u);
  EXPECT_EQ(titles.items[0].provenance, "manual");
  EXPECT_EQ(api.ext_request("DELETE", "/ext/titles/" + titles.items[0].id), "");
  try {
    api.ext_request("POST", "/ext/titles", {}, "{not json");
    FAIL();
  } catch (const Error& e) {
    EXPECT_EQ(e.http_status(), 400);
    EXPECT_EQ(e.ext_code(), "bad_request");
  }
}

TEST_F(Live, NonAdminIsForbidden) {
  auto login = Api::login(server, env("EOS_TEST_USER2"), env("EOS_TEST_PASSWORD2"), "bob-device");
  EXPECT_FALSE(login.admin);
  Options o = server;
  o.api_key = login.key;
  Api bob(o);
  EXPECT_FALSE(bob.user().admin);
  try {
    bob.start_scan();
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.forbidden());
  }
  try {
    bob.ext_request("POST", "/ext/titles", {}, R"({"name": "X"})");
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.forbidden());
    EXPECT_EQ(e.ext_code(), "forbidden");
  }
}

TEST_F(Live, ConcurrentCallsShareOneApi) {
  std::vector<std::thread> threads;
  std::atomic<int> ok{0};
  for (int t = 0; t < 8; ++t)
    threads.emplace_back([&] {
      for (int i = 0; i < 20; ++i)
        if (api.album_list({.size = 5}).size() == 2) ++ok;
    });
  for (auto& t : threads) t.join();
  EXPECT_EQ(ok, 160);
}

// Waits until `ok` holds, at most `ms`.
template <class F>
bool eventually(F ok, int ms = 5000) {
  for (int waited = 0; waited < ms; waited += 20) {
    if (ok()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return ok();
}

// Two devices of one user share the queue; one of them makes the sound.
TEST_F(Live, SyncSharedBetweenDevices) {
  auto opening = find_song("Opening").id, battle = find_song("Battle").id;
  SyncClient a(server, {"live-a", "Device A"}), b(server, {"live-b", "Device B"});
  std::mutex mutex;
  std::vector<std::string> errors;
  int changes = 0;
  a.on_error = [&](const std::string& m) {
    std::lock_guard lock(mutex);
    errors.push_back(m);
  };
  b.on_change = [&](const SyncState&, unsigned) {
    std::lock_guard lock(mutex);
    ++changes;
  };
  a.start();
  b.start();
  ASSERT_TRUE(eventually([&] { return a.status() == SyncStatus::connected && b.status() == SyncStatus::connected; }));
  ASSERT_TRUE(eventually([&] { return a.is_shared() && b.is_shared(); }));

  // An edit from one device reaches the other.
  const auto before = b.state().revision;
  ASSERT_TRUE(a.replace({opening, battle}));
  ASSERT_TRUE(eventually([&] { return b.state().revision > before; }));
  auto s = b.state();
  ASSERT_EQ(s.queue.size(), 2u);
  EXPECT_EQ(s.queue[0].track_id, opening);
  EXPECT_EQ(s.current_index(), 0u);
  {
    std::lock_guard lock(mutex);
    EXPECT_GT(changes, 0);
  }

  // The first device to report progress makes the sound.
  ASSERT_TRUE(b.progress({.entry_id = s.queue[0].entry_id, .position_ms = 1000, .playing = true}));
  ASSERT_TRUE(eventually([&] { return a.state().active_device_id == std::optional<std::string>("live-b"); }));
  EXPECT_TRUE(b.is_active());
  EXPECT_FALSE(a.is_active());
  EXPECT_GE(a.position_now(), 1000);

  // Remote commands from A move B's playback.
  ASSERT_TRUE(a.next());
  ASSERT_TRUE(eventually([&] { return b.state().current_entry_id == s.queue[1].entry_id; }));
  ASSERT_TRUE(a.set_volume(30));
  ASSERT_TRUE(eventually([&] { return b.state().volume == std::optional<int>(30); }));
  ASSERT_TRUE(a.jump("no-such-entry"));
  ASSERT_TRUE(eventually([&] {
    std::lock_guard lock(mutex);
    return !errors.empty();
  }));
  {
    std::lock_guard lock(mutex);
    EXPECT_EQ(errors[0], "No such entry: no-such-entry");
  }

  // A takes over the sound.
  ASSERT_TRUE(a.transfer("live-a"));
  ASSERT_TRUE(eventually([&] { return a.is_active() && !b.is_active(); }));
  ASSERT_TRUE(eventually([&] {
    for (const auto& d : b.state().devices)
      if (d.id == "live-a") return d.active;
    return false;
  }));

  // Another user's devices see none of it.
  auto login = Api::login(server, env("EOS_TEST_USER2"), env("EOS_TEST_PASSWORD2"), "bob-sync");
  Options bob = server;
  bob.api_key = login.key;
  SyncClient c(bob, {"live-bob", ""});
  c.start();
  ASSERT_TRUE(eventually([&] { return c.status() == SyncStatus::connected; }));
  EXPECT_TRUE(c.state().queue.empty());
  EXPECT_FALSE(c.is_shared());

  // When B goes, A is alone again.
  b.stop();
  EXPECT_EQ(b.status(), SyncStatus::stopped);
  EXPECT_FALSE(b.play());
  ASSERT_TRUE(eventually([&] { return !a.is_shared(); }));
  ASSERT_TRUE(a.clear());
  ASSERT_TRUE(eventually([&] { return a.state().queue.empty(); }));
}

TEST_F(Live, SyncRefusedKey) {
  Options bad = server;
  bad.api_key = "nope";
  SyncClient sync(bad, {"live-bad", ""});
  sync.start();
  EXPECT_TRUE(eventually([&] { return sync.status() == SyncStatus::unauthorized; }));
  EXPECT_FALSE(sync.play());
}

// Two players of one user: the active one acts at once and reports; the other is a
// remote control; play_here() moves the sound.
TEST_F(Live, PlayerActiveAndRemote) {
  auto opening = find_song("Opening"), battle = find_song("Battle");
  auto api_ptr = std::make_shared<Api>(server);
  PlayerOptions opts;
  opts.stream_url = [](const std::string& t) { return "track:" + t; };
  std::mutex mutex;
  std::vector<PlayRecord> saved;
  opts.save_plays = [&](const std::vector<PlayRecord>& p) {
    std::lock_guard lock(mutex);
    saved = p;
  };
  FakeOutput oa, ob;
  Player a(api_ptr, {"player-a", "A"}, oa, opts), b(api_ptr, {"player-b", "B"}, ob, opts);
  a.start();
  b.start();
  ASSERT_TRUE(eventually([&] {
    return a.state().connection == SyncStatus::connected && b.state().connection == SyncStatus::connected;
  }));
  ASSERT_TRUE(eventually([&] { return a.state().shared_with_others; }));

  // Nobody plays: A starts a queue and plays it at once, before the server answers.
  a.play_tracks({opening.id, battle.id}, 0);
  ASSERT_TRUE(eventually([&] { return oa.url() == "track:" + opening.id; }, 1000));
  ASSERT_TRUE(eventually([&] { return a.state().active && a.state().current_entry_id.has_value(); }));
  ASSERT_TRUE(eventually([&] { return oa.next() == "track:" + battle.id; }));  // gapless: handed over
  ASSERT_TRUE(eventually([&] {
    auto s = b.state();
    return !s.active && s.shared.active_device_id == std::optional<std::string>("player-a") &&
           s.current_track_id == opening.id && s.playing;
  }));
  EXPECT_TRUE(ob.url().empty());  // B makes no sound

  // A pauses: at once here, and B hears of it.
  a.pause();
  ASSERT_TRUE(eventually([&] { return oa.paused(); }, 1000));
  ASSERT_TRUE(eventually([&] { return !b.state().playing; }));
  a.play();
  ASSERT_TRUE(eventually([&] { return !oa.paused() && b.state().playing; }));

  // B is a remote control: its "next" and volume reach A's output.
  b.next();
  ASSERT_TRUE(eventually([&] { return oa.url() == "track:" + battle.id; }));
  ASSERT_TRUE(eventually([&] { return a.state().current_track_id == battle.id; }));
  b.set_volume(40);
  ASSERT_TRUE(eventually([&] { return oa.volume() == 40; }));

  // Repeat (the user's): set on B, the remote control, A plays by it: the last track
  // goes on to the first without a gap; the play is counted and reaches the server.
  const auto before = api_ptr->song(battle.id).play_count;
  b.set_repeat("all");
  ASSERT_TRUE(eventually([&] { return b.state().repeat == "all"; }));  // shown where it was set
  ASSERT_TRUE(eventually([&] { return a.state().repeat == "all" && oa.next() == "track:" + opening.id; }));
  oa.end_track();
  ASSERT_TRUE(eventually([&] { return b.state().current_track_id == opening.id; }));
  ASSERT_TRUE(eventually([&] { return api_ptr->song(battle.id).play_count > before; }));
  {
    std::lock_guard lock(mutex);
    EXPECT_TRUE(saved.empty());  // sent, so nothing left to keep
  }

  // B takes the sound over: it plays from where A was, A stops.
  b.play_here();
  ASSERT_TRUE(eventually([&] { return b.state().active && ob.url() == "track:" + opening.id; }));
  ASSERT_TRUE(eventually([&] { return !a.state().active && oa.url().empty(); }));
  // Repeat stays when playback moves; A, now the remote, turns it off.
  EXPECT_EQ(b.state().repeat, "all");
  a.set_repeat("off");
  ASSERT_TRUE(eventually([&] { return b.state().repeat == "off"; }));

  // With repeat off the last track ends the queue.
  b.next();
  ASSERT_TRUE(eventually([&] { return ob.url() == "track:" + battle.id; }));
  ob.end_track();
  ASSERT_TRUE(eventually([&] { return !b.state().playing && !a.state().playing; }));

  // B goes away while it is the active device: A's play takes over.
  b.stop();
  ASSERT_TRUE(eventually([&] { return !a.state().shared_with_others; }));
  a.play();
  ASSERT_TRUE(eventually([&] { return a.state().active && !oa.url().empty(); }));
  ASSERT_TRUE(eventually([&] { return a.state().shared.active_device_id == std::optional<std::string>("player-a"); }));
  a.clear();
  ASSERT_TRUE(eventually([&] { return oa.url().empty(); }));  // the queue is gone: nothing to play
}

// A track the server would not play is skipped; a stream that broke off goes on
// from where it stopped.
TEST_F(Live, PlayerSkipsFailuresAndResumesBrokenStreams) {
  auto opening = find_song("Opening"), battle = find_song("Battle");
  auto api_ptr = std::make_shared<Api>(server);
  PlayerOptions opts;
  opts.stream_url = [](const std::string& t) { return "track:" + t; };
  FakeOutput out;
  Player p(api_ptr, {"player-solo", "Solo"}, out, opts);
  p.start();
  ASSERT_TRUE(eventually([&] { return p.state().connection == SyncStatus::connected; }));
  p.play_tracks({opening.id, battle.id}, 0);
  ASSERT_TRUE(eventually([&] { return p.state().active && p.state().current_entry_id.has_value(); }));

  const int loads = out.plays();
  out.cut_at(30);
  ASSERT_TRUE(eventually([&] { return out.plays() > loads; }));
  EXPECT_EQ(out.url(), "track:" + opening.id);
  EXPECT_DOUBLE_EQ(out.start(), 30);

  out.fail();  // the server is there: the track's fault
  ASSERT_TRUE(eventually([&] { return out.url() == "track:" + battle.id; }));
  ASSERT_TRUE(eventually([&] { auto s = p.state();
    return s.shared.current() && s.shared.current()->track_id == battle.id; }));
  p.clear();
  ASSERT_TRUE(eventually([&] { return out.url().empty(); }));
}

TEST_F(Live, UsersManagedByAnAdministrator) {
  api.create_user("carol", "pw-carol");
  bool listed = false;
  for (auto& u : api.users())
    if (u.username == "carol") listed = !u.admin;
  EXPECT_TRUE(listed);

  Options o = server;
  o.api_key = Api::login(server, "carol", "pw-carol", "carol-device").key;
  Api carol(o);
  EXPECT_FALSE(carol.user().admin);
  try {
    carol.users();
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.forbidden());
  }

  // Her own password; her key keeps working.
  carol.change_password("carol", "pw-new");
  EXPECT_THROW(Api::login(server, "carol", "pw-carol", "again"), Error);
  EXPECT_FALSE(Api::login(server, "carol", "pw-new", "again").key.empty());
  carol.ping();

  api.update_user("carol", {.admin = true});
  EXPECT_TRUE(carol.user().admin);
  try {
    api.create_user("carol", "x");
    FAIL();
  } catch (const Error& e) {
    EXPECT_EQ(e.kind(), Error::Kind::subsonic);
    EXPECT_EQ(e.subsonic_code(), 0);
  }

  // Deleted: her keys stop working at once.
  api.delete_user("carol");
  try {
    carol.ping();
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.unauthorized());
  }
  try {
    api.delete_user("carol");
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.not_found());
  }

  // alice is the only administrator again: she cannot step down.
  try {
    api.update_user("alice", {.admin = false});
    FAIL();
  } catch (const Error& e) {
    EXPECT_EQ(e.subsonic_code(), 0);
  }
  EXPECT_TRUE(api.user().admin);
}

TEST_F(Live, ShareLinksAndSettings) {
  auto settings = api.settings();
  EXPECT_FALSE(settings.share_enabled);  // off until an administrator turns it on
  EXPECT_FALSE(settings.share_public_url);
  EXPECT_FALSE(api.user().share);
  auto opening = find_song("Opening");
  try {
    api.create_share({opening.id});
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.forbidden());
  }

  Options o = server;
  o.api_key = Api::login(server, env("EOS_TEST_USER2"), env("EOS_TEST_PASSWORD2"), "bob-share").key;
  Api bob(o);
  try {
    bob.update_settings({.share_enabled = true});
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.forbidden());
    EXPECT_EQ(e.http_status(), 403);
  }

  EXPECT_TRUE(api.update_settings({.share_enabled = true}).share_enabled);
  EXPECT_TRUE(api.settings().share_enabled);
  EXPECT_TRUE(api.user().share);

  auto s = api.create_share({opening.id}, "for you", 4102444800000);
  EXPECT_EQ(s.url, server.base_url + "/share/" + s.id);
  EXPECT_EQ(s.description, "for you");
  EXPECT_EQ(s.username, "alice");
  EXPECT_EQ(s.expires, "2100-01-01T00:00:00.000Z");
  EXPECT_EQ(s.visit_count, 0);
  ASSERT_EQ(s.songs.size(), 1u);
  EXPECT_EQ(s.songs[0].id, opening.id);

  api.update_share(s.id, {.description = "new", .expires_ms = 0});
  auto mine = api.shares();
  ASSERT_EQ(mine.size(), 1u);
  EXPECT_EQ(mine[0].description, "new");
  EXPECT_FALSE(mine[0].expires);
  EXPECT_TRUE(bob.shares().empty());  // only your own
  try {
    bob.delete_share(s.id);
    FAIL();
  } catch (const Error& e) {
    EXPECT_TRUE(e.not_found());
  }

  api.delete_share(s.id);
  EXPECT_TRUE(api.shares().empty());
  EXPECT_FALSE(api.update_settings({.share_enabled = false}).share_enabled);
  EXPECT_FALSE(api.user().share);
}

}  // namespace
