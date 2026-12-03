# クライアント向け：ユーザー管理と共有リンク

2026-12-03 にサーバーへ入れた変更のうち、クライアント（kleulir など）が知っておくことをまとめました。くわしい約束事は [rest-api.md](rest-api.md)、[ext-api.md](ext-api.md)、[configuration.md](configuration.md) にあります。クライアント側の対応が済んだら、このファイルは消してかまいません。

- ブランチ：`claude/user-management`（`main` の `879f013` から分岐）
- `libeos`（このリポジトリの `client/libeos`。kleulir はサブモジュール `external/eos` で取り込みます）に、今回の呼び出しをすべて入れました。kleulir はサブモジュールをこのブランチ（マージ後は `main`）に上げて、画面を作るだけです。

  | 呼び出し | libeos |
  | --- | --- |
  | `getUser` | `Api::user()`。`User::share` が `shareRole` です |
  | `getUsers`、`createUser`、`updateUser`、`deleteUser`、`changePassword` | `users()`、`create_user()`、`update_user(name, UserUpdate)`、`delete_user()`、`change_password()` |
  | `getShares`、`createShare`、`updateShare`、`deleteShare` | `shares()`、`create_share(ids, description, expires_ms)`、`update_share(id, ShareUpdate)`、`delete_share()`。結果は `Share` |
  | `GET` / `PATCH /ext/settings` | `settings()`、`update_settings(SettingsUpdate)`。結果は `ServerSettings` |

  エラーはほかの呼び出しと同じく `Error` を投げます。権限がないときは `forbidden()`、見つからないときは `not_found()`、キーが無効になったときは `unauthorized()` が真になります。最後の管理者や重複したユーザー名は `kind() == Error::Kind::subsonic` で `subsonic_code() == 0` です。

## 1. ユーザー管理（`/rest`、Subsonic 標準）

ユーザーは「管理者」と「一般」の 2 種類だけです。画面に出す役割は `adminRole` だけで十分です。ほかの役割（`streamRole` など）は固定値で、送っても無視されます。

| 呼び出し | 誰が | パラメータ | 応答 |
| --- | --- | --- | --- |
| `getUser` | 自分の分は誰でも、他人の分は管理者 | `username`（省略で自分） | `user` |
| `getUsers` | 管理者 | | `users.user[]`（ユーザー名順） |
| `createUser` | 管理者 | `username`、`password`、`adminRole`（既定 `false`） | 空 |
| `updateUser` | 管理者 | `username`。送った `password`、`adminRole` だけ変わります | 空 |
| `deleteUser` | 管理者 | `username` | 空 |
| `changePassword` | 自分の分は誰でも、他人の分は管理者 | `username`、`password` | 空 |

- パスワードは平文でも `enc:` ＋ 16 進数でもかまいません。空のパスワードは受け付けません。
- ユーザー名に使えるのは `A-Z`、`a-z`、`0-9`、`.`、`_`、`-` の 1〜64 文字です。入力の段階で弾くと親切です。

### エラー

| コード | 場面 | 画面での扱いの例 |
| --- | --- | --- |
| 0 | 既にあるユーザー名、使えないユーザー名、空のパスワード、**最後の管理者の削除や降格** | `error.message` をそのまま出すか、場面に合わせた文言にする |
| 10 | 必須のパラメータがない | — |
| 50 | 一般ユーザーが管理者だけの呼び出しをした | ボタンを出さないのが基本 |
| 70 | ユーザーがいない | 一覧を読み直す |

### 振る舞いで気をつけること

- **最後の管理者**は削除も降格もできません。自分を降格・削除するボタンは、ほかに管理者がいるときだけ有効にすると親切です。`updateUser` で降格が断られたときは、同時に送ったパスワードも変わりません。
- **自分の降格**：ほかに管理者がいれば、自分を一般ユーザーにできます。直後から管理者だけの呼び出しは 50 になるので、`getUser` を呼び直して画面を切り替えてください。
- **ユーザーの削除**：その人の API キー、端末、再生回数、星と評価、プレイリスト、キュー、共有リンクが一緒に消えます。取り消せないので、確認のダイアログを出してください。
  - 消された人の端末では、次の呼び出しから API キーがエラー 44 になり、`/ext/session` の WebSocket もサーバーから切られます。44 を受けたら、ログイン画面に戻すのが自然です。
- **パスワードの変更**：発行済みの API キーはそのまま使えます。`p=` 認証で覚えていた照合結果はすぐ捨てるので、古いパスワードはすぐに通らなくなります。トークン認証（`t`／`s`）のクライアントは新しいパスワードで作り直す必要があります。

## 2. 共有リンク（`/rest`、Subsonic 標準）

曲・アルバム・プレイリストを、ログインしていない人にも聴けるリンクにします。リンクを開くと、ジャケットと曲の一覧を出して順に再生する簡単なページが出ます。ダウンロードのボタンはありません。

**既定では無効です。** 管理者が `/ext/settings` で有効にするまで（下の 3）、4 つの呼び出しはすべてエラー 50、リンクは 404 です。`getUser` の `shareRole` が、有効かどうかを表します。共有のメニューは `shareRole` が `true` のときだけ出してください。

| 呼び出し | 誰が | パラメータ | 応答 |
| --- | --- | --- | --- |
| `getShares` | 誰でも（自分の分だけ） | | `shares.share[]`（新しい順） |
| `createShare` | 誰でも | `id`（曲・アルバム・プレイリスト。複数可）、`description`、`expires` | `shares.share[0]`（作ったもの） |
| `updateShare` | 作った人と管理者 | `id`。送った `description`、`expires` だけ変わります | 空 |
| `deleteShare` | 作った人と管理者 | `id` | 空 |

`share` の中身：

| 項目 | 意味 |
| --- | --- |
| `id` | リンクの ID |
| `url` | そのまま人に渡せる URL（`https://…/share/<ID>`）。クライアントで組み立てず、これを使ってください |
| `description` | 説明。空なら項目自体がありません |
| `username` | 作った人 |
| `created`、`expires`、`lastVisited` | ISO 8601（UTC、ミリ秒付き）。`expires` がなければ期限なし。`lastVisited` は一度も開かれていなければありません |
| `visitCount` | 再生ページが開かれた回数 |
| `entry[]` | 曲（`Child`） |

- `expires` は UNIX ミリ秒です。省略するか 0 以下で期限なしになります。`updateShare` で `expires=0` を送ると、期限を外せます。
- アルバムとプレイリストは、作った時点の曲に展開して保存します。あとから中身が変わっても、リンクの曲は変わりません。
- 共有できるプレイリストは、自分のものか公開のものだけです（ほかは 70）。1 つのリンクに入れられるのは 2000 曲までです。
- エラー：50 は共有が無効、70 は見つからない（他人の共有を変えようとしたときも 70）、10 は `id` がない、0 は曲が 0 件か多すぎる、です。
- 期限が切れたリンクも `getShares` には残ります。`expires` を見て「期限切れ」と表示し、消すか延ばすかを選べるようにすると親切です。
- 作った人を消すと、その人の共有リンクも消えます。
- 共有を無効にしても、リンクは消えません。もう一度有効にすれば、また開けます。

## 3. サーバーの設定（`/ext/settings`、管理者だけ）

新しい API です。サーバーを動かしたまま設定を変えられます。設定は DB に保存し、再起動しても残ります。

```http
GET /ext/settings
→ 200 {"shareEnabled": false, "sharePublicUrl": null}

PATCH /ext/settings
{"shareEnabled": true}
→ 200 {"shareEnabled": true, "sharePublicUrl": "https://music.example.com"}
```

- `shareEnabled`：共有リンクを使えるようにするか（既定は `false`）。変更はすぐに効きます。
- `sharePublicUrl`：共有リンクの先頭アドレス。サーバーの設定ファイル（`share.public_url`）で決める値で、ここでは読むだけです。`null` のときは、リクエストが届いたアドレスでリンクを作ります。変えようとすると 400 です。
  - 管理画面では「`sharePublicUrl` が `null` だと、LAN の中でしか開けないアドレスのリンクになることがある」と添えると親切です。
- 一般ユーザーが呼ぶと 403、知らない項目や型の違う値は 400 です。
- `shareEnabled` を切り替えたあとは、`getUser` を呼び直すと `shareRole` も変わっています。

## 4. 画面の案（kleulir）

kleulir の `docs/requirements.md` にある「管理者だけの画面は管理者のときだけ出す」に合わせると、たとえば次のようになります。

- **ユーザー管理**（管理者だけ）：一覧、追加（ユーザー名・パスワード・管理者にするか）、管理者の付け外し、パスワードの再設定、削除（確認つき）。
- **自分のアカウント**（全員）：パスワードの変更。
- **サーバーの設定**（管理者だけ）：共有リンクのオン・オフと、`sharePublicUrl` の表示。
- **共有**（`shareRole` が `true` のときだけ）：曲・アルバム・プレイリストのメニューに「共有リンクを作る」を置き、作ったら URL をコピーできるようにする。自分の共有の一覧で、説明と期限の変更、削除、開かれた回数の表示。
