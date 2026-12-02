# libeos

eos サーバーのクライアント用ライブラリです。UI は持ちません。デスクトップ（kleulir）と Pi のバックエンドが同じものを使います。サーバーの約束事は [docs/](../../docs/README.md) にあります。

今あるのは `Api`（`/rest` と `/ext` の呼び出し）と `SyncClient`（`/ext/session` の共有リモコン）です。mpv の制御と、再生端末としての振る舞い（ギャップレス、`progress`、再生回数）はこのあと足します。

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
```

- 自前のスレッドで接続し、`hello` を送り、切れたら 1, 2, 4 … 最大 30 秒の間隔でつなぎ直します。API キーが拒まれたら `SyncStatus::unauthorized` で止まります。
- サーバーの状態が正です。編集や操作は送るだけで、結果は `on_change` で（自分も含めた全端末に）返ってきます。手元で先に反映はしません。
- つながっていないときの送信は `false` を返し、あとで送ることもしません。
- `position_now()` は、サーバーの時計に合わせて再生中の位置を進めた値です。
- シャッフルはキューの機能ではありません。並べ替えてから `replace` や `append` で送ってください。リピートは再生端末が手元で扱います（最後の曲のあとで先頭へ `jump` するなど）。
- `on_change` と `on_error` の中から `stop()` を呼んだり、`SyncClient` を壊したりしないでください。
- WebSocket（ws、wss）に対応した libcurl が要ります。vcpkg なら `curl` の `websockets` 機能を有効にします。対応していないと `start()` のあと `SyncStatus::unsupported` になります。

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
| `libeos_tests` | JSON の読み取りと URL の組み立て、同期のメッセージ。サーバーは要りません |
| `libeos_live`（`tests/live.sh`） | 3 曲のライブラリを作って `eosd` を立て、全部の呼び出しと、2 台の端末での同期を実際に通します |

手元のサーバーに向けるときは、`EOS_TEST_URL`、`EOS_TEST_USER`、`EOS_TEST_PASSWORD` を付けて `libeos_live_tests` を直接動かします（`live.sh` のライブラリを前提にしたテストは失敗します）。
