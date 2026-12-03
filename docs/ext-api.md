# `/ext`：独自拡張 API

作品・フォルダ・楽曲・編曲・関係・仮想アルバム・候補を扱う REST 風の API です。標準の `/rest` には手を加えません。

## 共通の約束

- 本文と応答は JSON です（`Content-Type: application/json`）。
- 認証は `X-Api-Key` ヘッダーを基本にします。`/rest` と同じクエリの認証（`apiKey`、`u`+`t`+`s`）も使えます。
- 成功は 200。作成は 201、本文なしは 204 です。
- 失敗は HTTP のステータスと次の本文です。

  ```json
  {"error": {"code": "not_found", "message": "Album not found"}}
  ```

  | ステータス | `code` | 場面 |
  | --- | --- | --- |
  | 400 | `bad_request` | 本文がない・壊れている、値が不正 |
  | 401 | `unauthorized` | 認証できない |
  | 403 | `forbidden` | 一般ユーザーがライブラリを編集しようとした |
  | 404 | `not_found` | ID やパスが存在しない |
  | 405 | `method_not_allowed` | パスはあるがメソッドが違う |
  | 409 | `conflict` | 重複、既に判断済みの候補、物理アルバムの曲の編集 |
  | 409 | `tag_managed` | タグから作られたものの削除や改名（次のスキャンで戻るため） |
  | 429 | `too_many_requests` | ログインの失敗が多すぎる |
  | 500 | `internal` | 内部エラー |

- 一覧は `limit`（既定 100、上限 500）と `offset` で区切り、`{"items": [...], "total": N}` で返します。
- 曲は OpenSubsonic の `Child` と同じ形に、次の項目を足して返します。

  | 項目 | 意味 |
  | --- | --- |
  | `compositionId`、`arrangementId` | 曲が属する楽曲と編曲（ないときは `null`） |
  | `arrangementProvenance` | その紐付けの出どころ（`manual`・`tag`・`rule`・`llm`） |
  | `variationCount` | 同じ楽曲の、この曲以外の曲の数（編曲違いと演奏違い。関係でつながった曲は数えません）。楽曲が決まっていない曲は 0 |
  | `titleIds` | 曲が属する作品 |
  | `virtualAlbumIds` | 曲が入っている仮想アルバム |
  | `mainAlbumId` | 曲を代表するアルバム（[メインアルバム](#メインアルバム)）。選ばれているときだけ付きます |
  | `performanceKind`、`recordedDate` | 演奏の種類（`live`・`studio`）と収録日 |

- アルバムは `AlbumID3` の形に `kind`（`physical`・`virtual`）と `provenance` を足して返します。
- 楽曲、編曲、作品、フォルダ、関係も `provenance` を持ちます。推定（`rule`・`llm`）の関係には `confidence` も付きます。
- `?includeEstimated=false` を付けると、推定（出どころ 1）の紐付けを除いて返します。
- 権限：ライブラリの編集、候補の判断と登録、書き出しと読み込み、サーバーの設定は管理者だけです。読み取り、好きなバージョン、自分の API キーは一般ユーザーも使えます。

## 読み取り

| メソッドとパス | 返すもの |
| --- | --- |
| `GET /ext/info` | `apiVersion`（1）、`serverVersion`、`features`（グラフがあれば `graph`、曲の詳細があれば `songDetail` を含みます） |
| `GET /ext/scan` | `scanning`、`phase`、`count`、`folderCount`、`last`（直近のスキャンの件数） |
| `GET /ext/folders` | 全フォルダの平らな一覧（`id`、`name`、`parentId`、`sortOrder`、`albumCount`、`childCount`、`provenance`）。木はクライアントが組みます |
| `GET /ext/folders/{id}` | `folder`、`children`（直下のフォルダ）、`albums` |
| `GET /ext/albums?kind=all\|physical\|virtual` | アルバムの一覧（読みの順） |
| `GET /ext/albums/{id}` | アルバム、`song`（曲）、`folderIds`。物理なら `virtualAlbums`（その曲を含む仮想アルバム）、仮想なら `parentAlbums`（曲の元の物理アルバム） |
| `GET /ext/albums/{id}/titles` | `groups`：作品ごとの `{"title", "songs"}`。作品のない曲は `title: null`。複数の作品に属する曲は各グループに出ます。グループは最初の曲の曲順で並びます |
| `GET /ext/titles?query=` | 作品の一覧（`songCount` 付き） |
| `GET /ext/titles/{id}` | `title`、`albums`、`songs`（発売日、アルバム、曲順） |
| `GET /ext/compositions?query=` | 楽曲の一覧 |
| `GET /ext/compositions/{id}` | `composition`（作曲者付き）、`arrangements`（`{"arrangement", "songs"}`）、`relations` |
| `GET /ext/songs/{id}` | 曲 |
| `GET /ext/songs/{id}/versions` | 下記 |
| `GET /ext/songs/{id}/detail` | 下記。曲の詳細（紐付いているものの名前と出どころ、ファイル、タグ） |
| `GET /ext/search?q=` | 下記 |
| `GET /ext/graph?seed=` | 下記。関連する曲のグラフ（節と辺） |
| `GET /ext/suggestions?status=&rule=&method=` | 候補の一覧。`status` の既定は `pending`。確信度の高い順 |
| `GET /ext/suggestions/{id}` | 候補 |
| `GET /ext/preferred` | 自分の「好きなバージョン」の一覧 |

### `GET /ext/songs/{id}/versions`

```json
{
  "song": { "id": "…", "title": "…", "compositionId": "c1", "arrangementId": "a1" },
  "composition": { "id": "c1", "name": "…", "composers": [{"id": "…", "name": "…"}], "provenance": "tag" },
  "arrangements": [
    { "arrangement": { "id": "a2", "name": "Piano Ver.", "kind": "piano", "isImplicit": false }, "songs": [ … ] }
  ],
  "performances": [ … ],
  "related": [
    { "relation": { "id": "r1", "type": "derivative", "subtype": "tv_size", "direction": "out", "provenance": "rule" },
      "target": { "type": "track", "song": { … } } }
  ]
}
```

- `arrangements`：同じ楽曲の、この曲以外の編曲（曲のあるものだけ）。
- `performances`：同じ編曲の、この曲以外の曲。
- `related`：この曲と、この曲の楽曲に付いた関係。`direction` は、この曲（または楽曲）が `from` 側なら `out`、`to` 側なら `in`。`target` は相手で、曲なら `song`、楽曲なら `composition`。

### `GET /ext/songs/{id}/detail`

曲の詳細画面のための呼び出しです。その曲について分かっていることを 1 回で返します。同じ楽曲のほかの曲は返しません（`versions` を使います）。

```json
{
  "song": { "id": "…", "title": "…", "compositionId": "c1", "arrangementId": "a2", … },
  "album": { "id": "…", "name": "…", "kind": "physical", "provenance": "tag", … },
  "composition": { "id": "c1", "name": "…", "composers": [{"id": "…", "name": "…"}], "provenance": "tag" },
  "arrangement": { "id": "a2", "name": "Piano Ver.", "kind": "piano", "isImplicit": false, "arrangers": [ … ], "provenance": "tag" },
  "arrangementLink": { "provenance": "rule", "confidence": 0.9, "rule": "same_composition", "origin": "name" },
  "titles": [ { "title": { "id": "…", "name": "Game X", "kind": null, "year": null, "provenance": "tag" }, "link": { "provenance": "tag", "origin": "tag" } } ],
  "virtualAlbums": [ { "album": { "id": "…", "name": "…", "kind": "virtual", … }, "link": { "provenance": "tag", "origin": "tag" },
                       "discNumber": null, "trackNumber": 2 } ],
  "file": { "library": "Music", "path": "Box/02.flac", "size": 12345678, "modified": "…", "added": "…", "updated": "…",
            "audioMd5": "…", "hasEmbeddedArt": true, "musicBrainzRecordingId": null, "musicBrainzTrackId": null },
  "tags": { "TITLE": ["…"], "ARTIST": ["…", "…"] }
}
```

- `album`：曲の物理アルバム。`album` と `virtualAlbums` の各アルバムが、[メインアルバム](#メインアルバム)に選べるアルバムです。選ばれていれば `song.mainAlbumId` に入っています。
- `composition`、`arrangement`、`arrangementLink`：曲が入っている編曲と、その楽曲。楽曲が決まっていない曲では 3 つとも `null`。
- `arrangementLink`、`titles[].link`、`virtualAlbums[].link`：その紐付けの出どころ。`provenance` は必ずあり、推定のときは `confidence`（候補の確信度）と `rule`、分かっていれば `origin` と `originRef` が付きます（`/ext/graph` の辺と同じ項目）。`arrangement.provenance` は編曲そのものの出どころで、この曲との紐付けの出どころとは別です。
- `titles`：曲が属する作品（読みの順）。`virtualAlbums`：曲を含む仮想アルバム（読みの順）と、その中でのディスク番号と曲番号（決まっていなければ `null`）。どちらも、なければ空の配列。
- `file`：`path` はライブラリ（`library`）のフォルダからの相対パス。`added` は曲が最初にスキャンされた時刻、`updated` は最後に読み直した時刻、`modified` はファイルの更新時刻。`audioMd5` は FLAC の音声の MD5（ほかの形式では `null`）。
- `tags`：ファイルのタグそのまま。キーは大文字、値は文字列の配列（ファイルの中の順）。手作業の上書きは `song` に反映され、`tags` には反映されません。
- `includeEstimated=false` を付けると、推定の紐付けを除いて答えます。

### `GET /ext/search?q=`

`compositions`（`{"composition", "songs"}`、全編曲の曲）、`titles`（`{"title", "songCount", "songs"}`、先頭 10 曲）、`songs`、`albums`（仮想も含む）、`artists` を返します。楽曲のまとまりに入った曲は `songs` に重ねて出しません。`limit` で各種類の件数を変えられます（既定 20）。

### `GET /ext/graph?seed=`

ひとつの曲（または楽曲・作品・人物・アルバム）を中心に、つながりを節（`nodes`）と辺（`edges`）で返します。関連する曲をグラフで描くための API です。座標は返しません。配置はクライアントが決めます。

- まとまりは節にします。同じ楽曲の曲どうしは直接つながず、楽曲の節につなぎます。作品、人物、アルバムも同じです。
- 曲どうし（または曲と楽曲）を直接つなぐのは「関係」（`medley` など）と、`include=similar` のときの「類似」だけです。

| パラメータ | 意味 | 既定 |
| --- | --- | --- |
| `seed` | 中心の節。`種類:ID` の形。種類は `song`（`track` も可）・`composition`・`title`・`artist`・`album` | 必須 |
| `depth` | たどる段数（0〜4）。曲 → 楽曲 → 別の曲で 2 段です | 2 |
| `include` | たどる辺の種類（`,` 区切り）：`composition`・`relation`・`title`・`artist`・`album`・`similar` | `composition,relation,title` |
| `roles` | `artist` の辺を役割で絞ります（例：`composer,arranger`） | 全部 |
| `limit` | 節の上限（1〜1000）。中心に近い節から残します | 200 |
| `fanout` | 中心以外の節は、相手がこの数より多いと開きません（1〜1000） | 50 |
| `includeEstimated` | `false` で推定の紐付けを除きます | `true` |
| `origin` | つながりを出所（`origin`、下記）で絞ります（`,` 区切り）。例：`external,tag,manual` で、外部 DB が書いているものとタグと手作業だけ。出所のわからない推定は残りません。`similar` の辺は常に残ります。知らない語は 400 | 絞らない |
| `similarKind` | `similar` の辺に使う類似度の種類（`GET /ext/similarity`）。保存されていない種類は 400 です | `audio_embed` |
| `similarK` | `similar` の辺を、1 曲あたり点数の高い順に何本まで出すか（1〜50） | 5 |
| `similarMinScore` | これより点数の低い `similar` の辺は出しません | なし |
| `similarOtherAlbums` | `false` で、同じアルバム（物理）の曲も `similar` の相手にします | `true` |

```json
{
  "seed": "song:t1",
  "depth": 2,
  "nodes": [
    { "id": "song:t1", "type": "song", "label": "Main Theme", "distance": 0, "degree": 2, "expanded": true,
      "song": { … } },
    { "id": "composition:c1", "type": "composition", "label": "Main Theme", "distance": 1, "degree": 3,
      "expanded": true, "composition": { … } },
    { "id": "artist:a1", "type": "artist", "label": "Sato", "distance": 1, "degree": 466, "expanded": false,
      "artist": { "id": "a1", "name": "Sato" } }
  ],
  "edges": [
    { "from": "song:t1", "to": "composition:c1", "type": "performance", "arrangementId": "ar1",
      "arrangementName": null, "arrangementKind": "original", "isOriginal": true, "provenance": "tag" },
    { "from": "song:t4", "to": "composition:c1", "type": "quote", "directed": true, "relationId": "r1",
      "subtype": null, "position": null, "note": null, "provenance": "manual" }
  ],
  "truncated": false
}
```

節：

- `id` は `種類:ID`。そのまま次の呼び出しの `seed` に使えます。
- 種類と同じ名前の項目に本体が入ります（`song` は曲、`album` はアルバム、`composition`・`title` は読み取り API と同じ形、`artist` は `id` と `name`）。
- `distance`：中心からの段数。節は中心に近い順に並びます。
- `degree`：その節の相手の数（`include` の範囲で数えます）。
- `expanded`：相手が全部この応答に入っていれば `true`。`false` の節は、その節を `seed` にして呼ぶと続きが取れます。

辺：

| `type` | 向き（`from` → `to`） | 追加の項目 |
| --- | --- | --- |
| `performance` | 曲 → 楽曲 | `arrangementId`、`arrangementName`、`arrangementKind`、`isOriginal`（原曲なら `true`）。編曲は節にせず、ここに入れます |
| `medley`・`quote`・`derivative`・`cover`・`related` | 関係の `from` → `to` | `directed: true`、`relationId`、`subtype`、`position`、`note` |
| `title` | 曲 → 作品 | |
| `credit` | 曲・楽曲 → 人物 | `role`（`composer`・`arranger`・`artist` など）、`subRole`（楽器）。役割ごとに 1 本 |
| `album` | 曲 → アルバム | `virtual`（仮想アルバムなら `true`） |
| `similar` | 曲 — 曲（向きなし。`from` は相手を選んだ側） | `kind`、`score`（尺度は種類ごと）。`provenance` は `computed` |

- どの辺も `provenance` を持ちます。推定（`rule`・`llm`）には `confidence` と、それを作った候補の規則 `rule`（`musicbrainz_work`・`same_composition` など）も付きます。
- `origin`：つながりが何に基づくか（[link-origin.md](link-origin.md)）。`tag`（タグ）、`manual`（手作業）、推定なら `external`（外部 DB がそのつながりを書いている）・`audio`（音の解析）・`name`（名前の一致）・`llm`（言語モデルの推測）。出所のわからない推定（006 より前に作られ、候補の見つからない行など）には付きません。推定には `originRef`（根拠を確かめられる先。MusicBrainz の URL など）が付くことがあります。
- 辺は、応答に入った節どうしのものを全部返します（端の節どうしの辺も含みます）。
- `truncated`：`limit` に達して、たどるのをやめたときに `true`。
- 人物やアルバムは相手が数百になるので、`include` に書いたときだけたどります。書いても、`fanout` を超える節は開かずに `degree` だけ返します。
- `similar` の辺は**中心の曲からだけ**たどります（どの曲にも `similarK` 本あるので、段を重ねると節が増えすぎるため）。ほかの経路で入った曲どうしの `similar` の辺は、ふつうの辺と同じく返します。そのため `include=similar` では、中心以外の曲はたいてい `expanded: false` になります。その曲を `seed` にすると、その曲の近い曲が出ます。

## 編集（管理者）

書き込みはすべて手作業（出どころ 3）として保存します。タグ由来のものを削除すると 409 `tag_managed` です。紐付けを外すと「除外」の行として残り、再スキャンしても戻りません。

| メソッドとパス | 本文 | 説明 |
| --- | --- | --- |
| `POST /ext/relations` | `from`・`to`（`{"type": "track"\|"composition", "id"}`）、`type`、`subtype?`、`position?`、`note?` | `type` は `medley`・`quote`・`derivative`・`cover`・`related`。向きは「`from` が `to` を含む・引用する・元にする」。同じ組は 409 |
| `PUT /ext/relations/{id}` | `type?`、`subtype?`、`position?`、`note?` | |
| `DELETE /ext/relations/{id}` | | |
| `POST /ext/compositions` | `name`、`composers?`（名前の配列）、`musicBrainzWorkId?` | 原曲（暗黙の編曲）も一緒に作ります |
| `PUT /ext/compositions/{id}` | `name?`、`composers?`、`musicBrainzWorkId?` | 編集した楽曲は手作業扱いになり、タグから参照されなくなっても残ります |
| `DELETE /ext/compositions/{id}` | | タグ由来は 409 |
| `POST /ext/compositions/{id}/arrangements` | `name`、`kind?`、`arrangers?` | |
| `PUT /ext/arrangements/{id}` | `name?`、`kind?`、`arrangers?` | |
| `DELETE /ext/arrangements/{id}` | | タグ由来は 409 |
| `PUT /ext/songs/{id}/arrangement` | `arrangementId` | 曲を編曲に紐付けます |
| `DELETE /ext/songs/{id}/arrangement` | | 手作業の紐付けを消し、タグの紐付けに戻します |
| `POST /ext/titles` | `name`、`sortName?`、`kind?`、`year?` | 同じ名前（正規化して比較）は 409 |
| `PUT /ext/titles/{id}` | `name?`、`sortName?`、`kind?`、`year?` | |
| `DELETE /ext/titles/{id}` | | タグ由来は 409 |
| `PATCH /ext/songs/{id}/titles` | `add?`、`remove?`（作品 ID の配列） | |
| `POST /ext/folders` | `name`、`parentId?`、`sortOrder?` | 同じパスは 409 |
| `PUT /ext/folders/{id}` | `name?`、`parentId?`、`sortOrder?` | タグ由来のフォルダは `sortOrder` だけ変えられます。自分の下には移せません（400） |
| `DELETE /ext/folders/{id}` | | タグ由来は 409。下位フォルダも消えます |
| `PATCH /ext/albums/{id}/folders` | `add?`、`remove?`（フォルダ ID） | |
| `POST /ext/albums` | `name`、`sortName?`、`albumArtist?`、`tracks?`（曲 ID の配列、この順） | 仮想アルバムを作ります |
| `PATCH`（または `PUT`）`/ext/albums/{id}` | `name?`、`sortName?`、`cover?`、`albumArtists?` | 上書き。`null` で上書きを消してタグの値に戻します。`cover` は、ライブラリの中の画像ファイル（ライブラリのルートからの相対パス）をそのアルバムの絵にします（ライブラリの外や画像でないものは 400、`null` で元に戻す）。`albumArtists`（名前の配列、主要な順）は仮想アルバムだけ（物理は 409）で、表示名は ` / ` でつなぎます。仮想アルバムの絵は、`cover` がなければ先頭の曲の絵です |
| `DELETE /ext/albums/{id}` | | 手作業の仮想アルバムだけ。物理アルバムとタグ由来の仮想アルバムは 409 |
| `PATCH /ext/albums/{id}/tracks` | `add?`（曲 ID か `{"id", "disc", "track"}`）、`remove?` | 仮想アルバムだけ（物理は 409） |
| `PATCH /ext/songs/{id}` | `title?`、`sortTitle?`、`subtitle?` | 上書き。`null` でタグの値に戻します。検索にもすぐ反映されます |
| `PUT /ext/songs/{id}/main-album` | `albumId` | 曲のメインアルバムを選びます（下記）。曲が入っていないアルバムは 409 `conflict`、ないアルバムは 404。曲を返します |
| `DELETE /ext/songs/{id}/main-album` | | 選択を消します。曲を返します |

### メインアルバム

曲を代表するアルバムです。コレクション系のサントラの曲は、物理アルバム（ボックス）と作品ごとの仮想アルバムの両方に入っていることがあり、どれをその曲の「アルバム」として見せるかを選べます。

- 選べるのは、曲の物理アルバムか、曲が入っている仮想アルバム（`virtualAlbumIds`）です。
- ライブラリで 1 つだけ持ち、全員・全端末で同じです（仮想アルバムと同じくライブラリの情報なので、変えられるのは管理者だけ）。
- 選ばれていると、曲の `mainAlbumId` にそのアルバムの ID が入り、`coverArt` がそのアルバムのジャケット（`al-<アルバムID>_<更新時刻>`）になります。`/rest` の曲の `coverArt` も同じです。`albumId` と `album` は物理アルバムのままです。
- 選ばれていなければ `mainAlbumId` は付かず、`coverArt` は今までどおりです。クライアントは自分の既定（たとえば `virtualAlbumIds` の先頭）を使ってかまいません。
- 曲がそのアルバムから外れる（仮想アルバムから除く、アルバムが消える）と、選択は効かなくなり `mainAlbumId` も付きません。曲がアルバムに戻れば、選択も戻ります。`includeEstimated=false` では、推定の紐付けでしか入っていない仮想アルバムの選択も付きません。
- 書き出しと読み込み（`/ext/export`・`/ext/import`）では、上書き（`overrides`、`field: "main_album"`）として運ばれます。
- `/ext/info` の `features` に `mainAlbum` があれば使えます。

### 好きなバージョン（一般ユーザーも可）

| メソッドとパス | 本文 |
| --- | --- |
| `PUT /ext/compositions/{id}/preferred` | `songId` |
| `DELETE /ext/compositions/{id}/preferred` | |

シャッフルで同じ楽曲が重ならないようにするとき、クライアントはこの曲を優先します。

## 候補と推定

候補は、サーバーの規則（スキャンのたびに走る）か、外部のツール（LLM など）が出します。承認されるまでは本体のデータに入りません。

### 候補の形

```json
{
  "id": "…", "rule": "derivative", "method": "rule", "origin": "name", "originRef": null, "model": null, "score": 1.0,
  "status": "pending", "createdAt": "…", "decidedAt": null,
  "summary": "「Main Theme (TV Size) (Box)」→「Main Theme (Box)」: derivative（tv_size）",
  "targets": [{"type": "track", "id": "…", "name": "…"}],
  "proposal": { "action": "relation", … },
  "evidence": null
}
```

- `status`：`pending`、`accepted`、`auto_applied`、`rejected`、`stale`（タグや手作業で同じ情報が入って不要になった）。
- `origin`：候補が何に基づくか（`external`・`audio`・`name`・`llm`）。サーバーの規則はどれも `name` です。承認すると、候補が書いた推定の行に `origin` と `originRef` が写り、候補とは別に残ります（書き出しにも入ります）。
- `rule` の規則（サーバーがスキャンのたびに出すもの）：

  | 規則 | 条件 |
  | --- | --- |
  | `same_composition` | 楽曲が決まっていない曲どうしで、基本の曲名（派生の印と、末尾の括弧書き・「「作品名」より」を除いたもの）と作曲者が一致する。同じ基本の曲名と作曲者の曲をすでに持つ楽曲が 1 つだけあれば、その楽曲に入れる候補にし（`compositionId` 付き。曲が 1 曲でも出します）、`evidence` に `{"reason": "joins_composition", "matched": {一致した曲}, "note"}` を付ける。全部の曲が 30 秒以下のとき（ジングル）は、確信度を 0.4 に下げ、`evidence` に `{"reason": "jingle_length", "longestMs", "note"}` を付ける |
  | `performance_variant` | 同じ楽曲・基本の曲名・編曲者なのに、編曲が分かれている |
  | `derivative` | 「(TV Size)」「Instrumental」「Off Vocal」「Remix」などの曲と、同じアルバム（なければ同じ作品）の元の曲 |
  | `medley` | 曲名を `〜`・`～`・` / `・` - ` で分けた部分が別の曲名や楽曲名と一致する。末尾の「～…～」などは区切る前に除き、曲名に「メドレー」「Medley」があれば 2 つ以上、なければ 3 つ以上の一致が要る |

### `proposal` の種類

| `action` | 項目 | 承認すると |
| --- | --- | --- |
| `link_composition` | `name`、`composers`、`tracks`、`compositionId?` | 楽曲（なければ作る）の原曲に曲を紐付け。編曲者（`ARRANGER` タグか手作業）がある曲は、原曲ではなくその編曲者の編曲（名前なし。なければ作る）に入れます |
| `merge_arrangements` | `arrangementId`、`tracks` | 曲をその編曲に紐付け |
| `relation` | `type`、`subtype?`、`from`、`to`、`position?`、`note?` | 関係を作る |
| `medley` | `from`、`parts`（`[{"position", "to"}]`） | メドレーの関係を部分ごとに作る |
| `link_arrangement` | `composition`（`{"id"}` または `{"name", "composers?", "musicBrainzWorkId?"}`）、`arrangement`（`{"name", "kind?", "arrangers?"}`、省略で原曲）、`tracks`、`originalTracks?` | 楽曲（ID、MusicBrainz の Work ID、名前の順に探し、なければ作る）の、その名前の編曲（なければ作る）に曲を紐付け。`arrangement` を省略したときは `link_composition` と同じく、編曲者がある曲はその編曲者の編曲に入れます。`originalTracks`（任意）に挙げた曲は、同じ楽曲の原曲に入れます（「A は B の編曲」を 1 つの候補で表すため） |
| `link_title` | `tracks`、`titleId?` または `titleName` | 作品（なければ作る）に曲を入れる |
| `virtual_album` | `name`、`tracks`（順番どおり） | 仮想アルバム（なければ作る）に曲を入れる |

### 判断（管理者）

| メソッドとパス | 本文 | 説明 |
| --- | --- | --- |
| `POST /ext/suggestions/{id}/accept` | `{"edits": {…}}`（任意） | `edits` は `proposal` に重ねます（JSON Merge Patch）。修正したときは手作業（3）、そのままなら推定（1）として保存します |
| `POST /ext/suggestions/{id}/reject` | | 却下した候補は二度と出ません（`fingerprint` で判定） |
| `POST /ext/suggestions/batch` | `{"accept": [ids], "reject": [ids]}` | まとめて 1 トランザクションで |

判断済みの候補をもう一度判断すると 409 です。

### 推定の登録（管理者、`eos-estimate` などのツール用）

`POST /ext/suggestions`

```json
{"suggestions": [
  {"rule": "title", "model": "モデル名", "score": 0.95,
   "origin": "external", "originRef": "https://musicbrainz.org/work/…",
   "evidence": {"reason": "…", "urls": ["https://…"]},
   "proposal": {"action": "link_title", "titleName": "Game Z", "tracks": ["…"]}}
]}
```

- `method` は `llm` として保存します。`score` は確信度（0〜1）です。
- `origin`（任意）は、推定が何に基づくかです：`external`（外部 DB が、そのつながりを直接書いている）、`audio`（音の解析）、`name`（名前の一致。外部 DB の名前や別名と照らした場合も含む）、`llm`（言語モデルの推測。省略したとき）。ほかの語は、その 1 件のエラーです。`originRef`（任意）は根拠を確かめられる先（URL など）です。
- 1 件ずつ確かめて保存します。不正な 1 件は `errors` に入り、他は登録されます。
- 同じ推定（規則名と `proposal` が同じ）は `skipped` になります。却下済みのものも含みます。
- 設定 `estimate.auto_apply_min_confidence` が 0 より大きく、`score` がそれ以上なら、その場で推定（1）として取り込み、`auto_applied` にします。
- 応答（201）：`{"created": [ids], "autoApplied": N, "skipped": N, "errors": [{"index", "code", "message"}]}`

## ログインと API キー

| メソッドとパス | 本文 | 説明 |
| --- | --- | --- |
| `POST /ext/auth/login` | `username`、`password`、`deviceName` | 認証なしで呼べます。端末用の API キーを発行します（201：`id`、`key`、`username`、`admin`）。失敗の数は `/rest` と同じく制限します |
| `GET /ext/apikeys` | | 自分のキーの一覧（キーそのものは返しません） |
| `POST /ext/apikeys` | `deviceName` | 新しいキー（`key` はこのときだけ返します） |
| `DELETE /ext/apikeys/{id}` | | 無効にします。他人のキーは管理者だけ |

## サーバーの設定（管理者）

サーバーを動かしたまま変えられる設定です。データベースに保存し、再起動しても残ります。

| メソッドとパス | 本文 | 説明 |
| --- | --- | --- |
| `GET /ext/settings` | | `{"shareEnabled": false, "sharePublicUrl": null}` |
| `PATCH /ext/settings` | `{"shareEnabled": true}` | 送った項目だけを変え、変えたあとの設定を返します。すぐに効きます |

- `shareEnabled`：共有リンク（`/rest` の `createShare` など、と公開ページ `/share/<ID>`）を使えるようにするか。既定は `false`。`false` の間は作れず、作ったリンクも開けません（消えはしません）。
- `sharePublicUrl`：共有リンクの先頭。設定ファイルの `share.public_url` で、ここでは見せるだけです（変えようとすると 400）。
- 知らない項目、型の違う値は 400 です。

## 書き出しと読み込み（管理者）

- `GET /ext/export`：手作業と承認済みの情報、判断済みの候補、上書き、好きなバージョンを JSON で返します（`format: "eos-export"`、`version: 1`）。
- `POST /ext/import`：書き出した JSON を読み込みます。新しいデータベースでも、スキャンのあとに読み込めば元に戻ります。
  - 曲は ID、PID、音声の MD5、パスの順で照合します。アルバムは ID、PID の順です。
  - 照合できなかった数を `unmatched` で返します。
  - 2 回読み込んでも重複しません。
- 応答：`{"imported": {"titles": N, …}, "unmatched": {"tracks": N, "albums": N}}`
- 類似度（下記）は書き出しに入りません。ツールで作り直します。

## 類似度（管理者、`audio-embed` などのツール用）

曲どうしの類似度を、種類（`kind`）ごとに丸ごと入れ替えて保存します。音が似ているかどうかのような目安で、楽曲や関係のような「事実」ではありません。候補の承認の流れには乗らず、出どころも持ちません。設計は [similarity.md](similarity.md) にあります。

| メソッドとパス | 説明 |
| --- | --- |
| `GET /ext/similarity` | 種類の一覧（`items`、`total`） |
| `PUT /ext/similarity/{kind}` | その種類を丸ごと入れ替えます（1 トランザクション） |
| `DELETE /ext/similarity/{kind}` | その種類を消します（204。ない種類は 404） |

`PUT` の本文：

```json
{
  "model": "laion/larger_clap_music",
  "params": { "windows": 6, "centered": true, "k": 50 },
  "trackCount": 1823,
  "pairs": [["<曲 ID>", "<曲 ID>", 0.8197], ...]
}
```

- `kind` は `a-z`・`0-9`・`_` の 1〜64 文字です。
- `model` は必須です。`params` は任意のオブジェクトで、そのまま一覧に返します。`trackCount` は計算に入った曲の数で、省くと組のある曲の数になります。
- 組の向きは問いません。同じ組が 2 回あれば点数の高いほうを残し、同じ曲どうしの組は捨てます。
- 知らない曲 ID を含む組は飛ばし、`skipped` に数を返します。
- 点数の尺度は種類ごとに決まります。種類をまたいで比べません。
- 本文の上限は 8 MB です（曲ごと 50 件で、1823 曲が約 4 MB）。
- 応答：`{"kind", "pairCount", "skipped", "trackCount"}`
- 一覧の 1 件：`{"kind", "model", "params", "trackCount", "pairCount", "createdAt"}`（`createdAt` は UNIX ミリ秒）
- 曲が削除される（`purge`）と、その曲の組も消えます。`missing` の曲の組は残ります。

## アーティストの画像

アーティストの写真やロゴを、出どころと一緒に保存します。サーバーは画像を自分では探しません。手作業か、候補を探すツールが登録します。配信は `/rest/getCoverArt`（`id` はアーティストの `coverArt`）です。

| メソッドとパス | 本文 | 説明 |
| --- | --- | --- |
| `GET /ext/artists` | | 全アーティストの一覧（`items`、読みの順）：`id`、`name`、`sortName`、`musicBrainzId`、`roles`（`albumartist`・`artist`・`composer` など）、`albumCount`（アルバムアーティストになっているアルバムの数）、`songCount`（曲のタグに名前がある曲の数）、画像があれば `coverArt`。`getArtists` はアルバムアーティストだけなので、作曲者や演奏者はここで探します |
| `GET /ext/artists/{id}` | | アーティスト 1 人とそのアルバムと曲。下記 |
| `GET /ext/artist-images` | | 画像のあるアーティストの一覧（`items`、読みの順） |
| `GET /ext/artists/{id}/image` | | 画像の情報。画像がなければ 404 |
| `PUT /ext/artists/{id}/image`（管理者） | `data`（画像を base64 で）、`sourceUrl?`、`license?`、`credit?` | 画像を置き換える。JPEG・PNG・GIF・WebP、10 MB まで |
| `DELETE /ext/artists/{id}/image`（管理者） | | 画像を消す |

```json
{ "artistId": "…", "coverArt": "ar-…_1795870683", "mime": "image/jpeg", "size": 183422,
  "sourceUrl": "https://commons.wikimedia.org/wiki/File:…", "license": "CC BY-SA 4.0", "credit": "…", "updated": "…" }
```

- 画像は送られたまま保存し、`getCoverArt` の `size` に合わせて縮めます（ほかのジャケットと同じキャッシュ）。
- `sourceUrl`・`license`・`credit` は表示と再配布のための控えです。サーバーは中身を確かめません。
- 画像は書き出し（`/ext/export`）に入りません。データベースのバックアップには入ります。
- `/ext/info` の `features` に `artistImages` があれば使えます。

### `GET /ext/artists/{id}`

```json
{
  "artist": { "id": "…", "name": "Kato", "roles": ["artist", "composer"], "albumCount": 0, "songCount": 3, … },
  "albums": [ { "id": "…", "name": "…", "kind": "physical", … } ],
  "credits": [
    { "role": "artist", "songs": [ … ] },
    { "role": "composer", "songs": [ … ] }
  ]
}
```

- `artist`：一覧（`GET /ext/artists`）と同じ形。
- `albums`：アルバムアーティストになっているアルバム（発売日の順、仮想アルバムも含みます）。アルバムを持たないアーティスト（作曲者、ゲスト参加など）では空の配列。
- `credits`：そのアーティストが関わった曲を、役割ごとにまとめたもの。役割は `artist`・`composer`・`lyricist`・`arranger`・`conductor`・`performer` の順で、曲のあるものだけ。同じ曲が複数の役割に出ることがあります。曲は発売日、アルバム、曲順の順。
- `composer` には、曲のタグに名前がある曲に加えて、そのアーティストが作曲者になっている楽曲の曲も入ります。`arranger` も同じく、編曲者になっている編曲の曲が入ります。そのため `songCount` より多くなることがあります。`includeEstimated=false` を付けると、推定の楽曲・編曲による分を除きます。
- `/ext/info` の `features` に `artistDetail` があれば使えます。

## WebSocket

`GET /ext/session`：共有リモコンの WebSocket です。[sync.md](sync.md) を見てください。
