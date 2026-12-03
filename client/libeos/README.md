# libeos

eos サーバーのクライアント用ライブラリです。UI は持ちません。デスクトップ（kleulir）と Pi のバックエンドが同じものを使います。サーバーの約束事は [docs/](../../docs/README.md) にあります。

あるのは次の 4 つです。

- `Api`：`/rest` と `/ext` の呼び出し
- `SyncClient`：`/ext/session` の共有リモコン（キューと再生状態の同期）
- `Player`：端末としての再生。鳴らす端末なら出力を動かし、そうでなければリモコンになります
- `Mpv`：mpv を子プロセスで動かす出力（`Output`）。Windows と Linux で動きます

## 使い方

```cpp
#include <eos/client/api.h>
using namespace eos::client;

// 初回：ユーザー名とパスワードを、この端末用の API キーに替える
auto login = Api::login({.base_url = "http://nas:4540"}, "alice", password, "desktop");

Api api({.base_url = "http://nas:4540", .api_key = login.key, .client_name = "kleulir"});
for (const Album& a : api.album_list({.type = "newest", .size = 50})) { … }
Album album = api.album(id);                       // 曲つき
std::string url = api.stream_url(album.songs[0].id);  // mpv に IPC で渡す

// 関連する曲のグラフ（節と辺）。開いていない節（expanded == false）は、その id を seed にして呼び直す
Graph g = api.graph({.seed = "song:" + album.songs[0].id});
Graph more = api.graph({.seed = g.nodes[1].id, .depth = 1});

// 曲の詳細：楽曲・編曲・作品の名前と出どころ、ファイル、タグ
SongDetail d = api.song_detail(album.songs[0].id);

// 管理者：ユーザー管理と、共有リンクのオン・オフ
api.create_user("carol", password);
api.update_user("carol", {.admin = true});
api.update_settings({.share_enabled = true});

// 共有リンク（api.user().share が true のとき）。url をそのまま人に渡す
Share s = api.create_share({album.id}, "聴いてみて");
```

- eos ではない OpenSubsonic サーバー（Navidrome など）には `Api::token_login()` で入ります。返ってきた `username`、`token`、`salt` を `Options` に入れると、`/rest` の呼び出しがトークン認証（`u`、`t`、`s`）で通ります。`/ext` はありません。
- 呼び出しはサーバーの応答を待ちます。UI スレッドではなく作業用のスレッドから呼んでください。
- 1 つの `Api` を複数のスレッドから同時に使えます。接続は開いたまま使い回します。
- 失敗は `eos::client::Error` を投げます。`offline()`（つながらない）、`unauthorized()`、`forbidden()`、`not_found()` で場合分けできます。
- `stream_url()` などの URL は API キーを含みます。コマンドライン引数やログに出さないでください。
- まだ関数にしていない `/ext`（編集、候補、書き出し）は `ext_request()` で JSON のまま呼べます。
- 公開ヘッダーは標準ライブラリだけに依存します（libcurl と nlohmann/json は中で使うだけです）。

## 同期（SyncClient）

同じアカウントでつないだ端末どうしで、1 つのキューと再生状態を共有します（[docs/sync.md](../../docs/sync.md)）。音を鳴らすのは再生端末 1 台で、ほかの端末は表示と操作をします。

```cpp
#include <eos/client/sync.h>

SyncClient sync({.base_url = "http://nas:4540", .api_key = key, .client_name = "kleulir"},
                {.device_id = id, .device_name = "Desktop"});   // id は端末ごとに固定
sync.on_change = [&](const SyncState& s, unsigned what) {
  // SyncClient のスレッドから呼ばれる。UI のスレッドへ渡す
  // what: sync_queue / sync_playback / sync_devices / sync_connection
};
sync.start();

sync.replace({song1, song2, song3}, /*current_index=*/0);  // キューを置き換える
sync.append({song4});
sync.play();
sync.next();

if (sync.is_active()) { /* この端末が鳴らす。10 秒ごとなどに progress を送る */ }
sync.progress({.entry_id = entry, .position_ms = 42000, .playing = true});
if (sync.is_shared()) { /* ほかの端末もつながっている（共有中） */ }
sync.transfer("pi-livingroom");  // 鳴らす端末を替える
sync.forget("old-laptop");       // 使わなくなった端末を一覧から消す（接続していないものだけ）
```

- 自前のスレッドで接続し、`hello` を送り、切れたら 1, 2, 4 … 最大 30 秒の間隔でつなぎ直します。API キーが拒まれたら `SyncStatus::unauthorized` で止まります。
- サーバーの状態が正です。編集や操作は送るだけで、結果は `on_change` で（自分も含めた全端末に）返ってきます。手元で先に反映はしません。
- つながっていないときの送信は `false` を返し、あとで送ることもしません。
- `position_now()` は、サーバーの時計に合わせて再生中の位置を進めた値です。
- シャッフルはキューの機能ではありません。並べ替えてから `replace` や `append` で送ってください。リピートは再生端末が手元で扱います（最後の曲のあとで先頭へ `jump` するなど）。
- `on_change` と `on_error` の中から `stop()` を呼んだり、`SyncClient` を壊したりしないでください。
- WebSocket（ws、wss）に対応した libcurl が要ります。vcpkg なら `curl` の `websockets` 機能を有効にします。対応していないと `start()` のあと `SyncStatus::unsupported` になります。

## 再生（Player と Mpv）

`Player` は 1 台の端末の再生を受け持ちます。中に `SyncClient` を持ち、この端末が鳴らす端末（再生端末）なら `Output`（`Mpv` など）を動かし、そうでなければほかの端末へのリモコンになります。

```cpp
#include <eos/client/mpv.h>
#include <eos/client/player.h>

auto api = std::make_shared<Api>(Options{.base_url = url, .api_key = key, .client_name = "kleulir"});
Mpv mpv({.client_name = "kleulir", .volume = 80});  // mpv は PATH か EOS_MPV から
Player player(api, {.device_id = id, .device_name = "Desktop"}, mpv,
              {.pending_plays = saved_plays, .save_plays = [](auto& plays) { /* 保存する */ }});
player.on_change = [&](const PlayerState& s, unsigned what) { /* UI のスレッドへ渡す */ };
player.start();

player.play_tracks({song1, song2, song3}, 0);  // キューを置き換えて、すぐ鳴らす
player.pause();
player.next();
player.set_repeat("all");
player.sync().append({song4});  // 再生を始めない編集は SyncClient で
int64_t ms = player.position_ms();  // 表示用の位置
```

- **再生端末は手元を先に動かします。** 再生・一時停止・シーク・次の曲などは、サーバーの返事を待たずに出力に当て、あとから `progress` で知らせます。サーバーに届かないあいだも、手元のキューで再生を続けます。つなぎ直したら、この端末の位置をサーバーに送ります。
- **サーバーから届いた状態には、手元と違うところだけ従います。** 違うところとは、別の曲、再生中かどうか、2 秒より大きい位置のずれです。自分の報告がサーバーから戻ってくるまでに届いたものには従いません（自分の報告で上書きされるからです）。
- **再生端末でない端末の操作は、サーバーに送るコマンドになります。** 再生端末がいない、またはつながっていないときに再生を押すと、その端末が再生端末になります。`play_here()` で、この端末に鳴らす役を移します。
- **ギャップレスで次の曲に移ります。** 次の曲を出力に前もって渡すので、曲の境目に隙間ができません。
- **リピートは、この端末だけの設定です**（`off`・`all`・`one`）。シャッフルはモードではありません。並べ替えてから `play_tracks()` に渡してください。
- **再生回数は、再生端末が曲を最後まで鳴らしたときに `scrobble` で送ります。** 送れなかった分は `save_plays` で保存してもらい、次に起動したとき `pending_plays` で返してもらいます。
- **曲が再生できなかったときは、まずサーバーに ping を送ります。** サーバーが応えるなら、その曲の問題として次の曲へ進みます（3 曲続けて失敗したら止めます）。応えないなら、その位置で待ち、サーバーが戻ったら続けます。途中で切れた曲は、切れた位置から 1 度だけかけ直します。
- **`Mpv` は、アプリが終わると一緒に終わります。** アプリが落ちても残りません（Windows はジョブオブジェクト、Linux は親プロセスの終了シグナルを使います）。mpv が落ちたときは `lost` を知らせるので、`Player::set_output()` でほかの出力に替えられます。
- **`on_change` は Player のスレッドから呼ばれます。** UI のスレッドへ渡してください。

## アプリに組み込む

eos のリポジトリをサブモジュールなどで置き、CMake から足します。

```cmake
add_subdirectory(third_party/eos/client/libeos)
target_link_libraries(kleulir PRIVATE eos::client)
```

必要なもの：C++20、CMake 3.21 以上、libcurl 8.11 以上、nlohmann/json 3。

## ビルドとテスト

リポジトリの `scripts/dev.sh test` で、サーバーと一緒にビルドしてテストします。

| テスト | 内容 |
| --- | --- |
| `libeos_tests` | JSON の読み取りと URL の組み立て、同期のメッセージ、`Mpv`（mpv があるときだけ。音は出しません）。サーバーは要りません |
| `libeos_live`（`tests/live.sh`） | 3 曲のライブラリを作って `eosd` を立て、全部の呼び出しと、2 台の端末での同期と再生（出力は偽物）を実際に通します |

手元のサーバーに向けるときは、`EOS_TEST_URL`、`EOS_TEST_USER`、`EOS_TEST_PASSWORD` を付けて `libeos_live_tests` を直接動かします（`live.sh` のライブラリを前提にしたテストは失敗します）。
