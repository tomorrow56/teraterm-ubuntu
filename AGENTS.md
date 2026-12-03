# AGENTS.md — Tera Term Ubuntu 引き継ぎ資料

macOS 上の Devin セッションから、Ubuntu 上の Devin へ作業を引き継ぐための資料です。
このファイルはプロジェクトのルール/メモとしても使います。新しく分かったことは追記してください。

## プロジェクト概要

- リポジトリ: <https://github.com/tomorrow56/teraterm-ubuntu>
  (旧名 `teraterm-Ubuntu`。GitHub 側でリネーム済み、旧 URL はリダイレクトされる)
- fork 元: teraterm-mac/teraterm-mac (TeraTermProject/teraterm の fork)
- 目的: Tera Term の主な使い方を Ubuntu で使えるようにする
- 方針: Windows 版や Mac 版のソースは移植していない。**C + GTK3 + VTE で新規実装**
- 担当範囲は **`ubuntu/` だけ**。`macos/` (Swift) とそれ以外 (Windows 版ソース) には手を入れない
- ユーザー: tomorrow56 (日本語でやり取りする。Ubuntu 実機 `firebat` で動作確認している)

## ディレクトリ構成

```text
ubuntu/
  meson.build                 ビルド定義 (version はここで管理)
  src/
    main.c                    App (ウインドウ共通: notebook/メニュー/ステータス) と
                              Session (タブごとの接続状態)。メニューバー、接続の開始/切断、
                              pty spawn (SSH/ローカル共通 spawn_in_pty)、
                              シリアル自動再接続、ログ記録
    connect_dialog.c          「新しい接続」ダイアログ (SSH/Telnet/ローカル/シリアル)
                              Pick (MenuButton+Popover)、デバイス一覧、秘密鍵選択
    fd_session.c              fd と VTE をつなぐ FdSession + Telnet の IAC 処理 + ログ出力
    serial.c / serial.h       termios 設定、デバイス列挙 (glob)
    tcp.c / tcp.h             GSocketClient で接続し fd を dup して返す (Telnet 用)
    config.c                  ~/.config/tera-term-ubuntu/config.ini (GKeyFile)
    session.h                 ConnParams、FdSession API、config API
  data/
    tera-term-ubuntu.desktop
    tera-term-ubuntu.svg      アイコン (hicolor/scalable/apps)
  packaging/
    DEBIAN/control
    build-deb.sh              release ビルドして dist/*.deb を作る
  dist/
    tera-term-ubuntu_0.1.0_amd64.deb   CI でビルドしたものをコミットしている
.github/workflows/build-ubuntu-deb.yml  ubuntu/** の push で deb をビルド (dist/ は除外)
README.md                     トップ README (Tera Term Ubuntu 用に書き換え済み)
ubuntu/README.md              詳しい README
```

## 設計

- **複数接続は GtkNotebook のタブ**。接続状態はタブごとの `Session` (term/fd_sess/pty/conn/logf 等) が持ち、
  ページ widget の `g_object_set_data_full("session")` で管理。メニューは現在タブに作用する
  - 未接続タブは次の「新しい接続」で再利用。接続中のタブで新しい接続を選ぶと新タブが足される
- すべての接続は **FdSession** を通す。
  - 受信: `g_io_add_watch` → (Telnet なら IAC を除く) → `vte_terminal_feed`。ログが有効ならファイルへも書く
  - 送信: VTE の `commit` シグナル → fd に `write`
  - 切断: HUP/ERR で `fd_session_close` → `on_close` コールバック
- **SSH / ローカル**: `spawn_in_pty` が `vte_pty_new_sync` で自分の pty を作り、
  `vte_pty_spawn_async` で `ssh` またはログインシェル (`$SHELL` → `pw_shell` → `/bin/bash`) を起動。
  pty マスター fd を FdSession に渡す。
  - **`vte_terminal_set_pty()` は呼ばない**。呼ぶと VTE も pty に書き込み、入力が二重になる (v0.3.2 で直した不具合)
  - spawn 時の環境に `TERM=xterm-256color` / `COLORTERM=truecolor` を入れる。
    GUI から起動すると TERM が無く、リモートが dumb 端末として扱う
  - 端末サイズ変更は **`resize-window`** → `vte_pty_set_size`。
    `window-size-changed` というシグナルは VTE に存在しない (v0.1 まで無効なままだった)
  - 秘密鍵パスの先頭 `~` は自分で展開する (シェルを通さないため)
- **Telnet**: WILL→DONT、DO→WONT ですべて断る最小実装。SB..SE は読み飛ばす。NAWS などは未対応
- **シリアル**: `O_NONBLOCK` で open、`cfmakeraw`、フロー制御なし。
  切断されると `want_serial` が TRUE の間、500ms ごとに open し直す (デバイスのリセット対策)。
  「切断」メニューか新しい接続で止まる
- プルダウンは GtkComboBox を使わない。押したまま離すと選択されてしまうため。
  `GtkMenuButton + GtkPopover + GtkListBox` (`pick_new`) で、高さ 300px のスクロール付き (`scroll_wrap`)
- 画面クリアは `\033[H\033[2J` を feed する (`vte_terminal_reset(TRUE, FALSE)` では画面が消えなかった)

## ビルド・確認方法 (Ubuntu)

```sh
sudo apt install build-essential meson libgtk-3-dev libvte-2.91-dev
cd ubuntu
meson setup build          # 2 回目以降は不要
meson compile -C build
./build/tera-term-ubuntu
./packaging/build-deb.sh   # dist/tera-term-ubuntu_<ver>_amd64.deb
sudo apt install ./dist/tera-term-ubuntu_<ver>_amd64.deb
```

- テストはまだない。変更したら最低でもビルドが通ること (警告なし: `warning_level=2`) と、実機での動作を確認する
- macOS では brew の gtk+3 / vte3 を入れてコンパイル確認だけしていた。Ubuntu では実際に起動して確認できる
- `ubuntu/build*/` と `ubuntu/packaging/root/` は .gitignore 済み

## リリース手順 (これまでのやり方)

1. `ubuntu/meson.build` の `version` を上げる
2. **`ubuntu/src/main.c` の `gtk_about_dialog_set_version(..., "x.y.z")` も同じ値にする** (今は手で合わせている)
3. コミットして push → GitHub Actions `Build Ubuntu .deb` が動く
4. `gh run download <run-id> -n tera-term-ubuntu-deb -D ubuntu/dist` (古い deb は消す) → コミットして push
   - Ubuntu 上なら `./packaging/build-deb.sh` で作った deb を使ってもよい
5. `gh release create v<ver> ubuntu/dist/tera-term-ubuntu_<ver>_amd64.deb --title "Tera Term Ubuntu v<ver>" --notes "..."`
   - リリースノートは日本語。変更点 + インストール方法

コミットの書式: 英語の件名 (`vX.Y.Z: ...`) + 理由を書いた本文 + 末尾に

```text
Generated with [Devin](https://devin.ai)

Co-Authored-By: Devin <158243242+devin-ai-integration[bot]@users.noreply.github.com>
```

git config は変えない。今までは `git -c user.name="Devin" -c user.email="158243242+devin-ai-integration[bot]@users.noreply.github.com" commit ...` を使っていた。

## 現在の状態 (2026-12-04 時点)

- 最新リリースは **`v0.2.1`** (v0.2.0: タブ化 + ローカルシェル、v0.2.1: タブ切替時の UI 遅延修正)。タグ v0.1.0〜v0.2.1
- リリース: <https://github.com/tomorrow56/teraterm-ubuntu/releases/tag/v0.2.1> (deb 添付済み)
- dist/ には `tera-term-ubuntu_0.2.1_amd64.deb` (ローカルの `build-deb.sh` で作成)
- 注意: GtkNotebook の `switch-page` は RUN_LAST で、ハンドラ内の `get_current_page` は切替前を返す。ページは引数を使うこと
- 次に出す版は **v0.2.1 / v0.3.0** から (v0.3.x は過去に一度使った番号なので注意)

### できていること

- **複数接続のタブ切り替え** (GtkNotebook、タブに閉じるボタン、Ctrl+Shift+N で新しい接続、ファイル→タブを閉じる)
- SSH (ユーザー名・ポート・秘密鍵。参照ボタンで選べ、隠しファイル表示と `~/.ssh` のショートカット付き)
- Telnet / ローカルシェル / シリアル (ボーレート 9600〜921600、データ長 7/8、パリティ、ストップビット)
  ※ 生 TCP 接続はユーザーの指示で削除し、代わりにローカルシェルにした (2026-12-04)
- メニューバー: ファイル (新しい接続/ログ記録/切断/終了)、編集 (コピー/貼り付け/すべて選択/画面クリア/スクロールバック消去)、
  設定 (フォント)、コントロール (Break 送信/端末リセット)、ヘルプ (バージョン情報)
- 縦スクロールバー、スクロールバック 10000 行、Ctrl+Shift+C/V
- シリアル自動再接続、前回の接続先とフォントの保存、アイコン

### ユーザーの確認がまだのもの

1. ~~SSH で入力がおかしい件~~ → **解決済み** (2026-12-04、firebat で Mac への SSH を確認。
   `TERM=xterm-256color` を渡したのが効いた)
2. 秘密鍵選択ダイアログで `~/.ssh` が見えるか (v0.3.5 で修正)
3. シリアル自動再接続が実際のデバイスのリセットで動くか

### 気づいている問題・改善したいところ

- バージョン番号が `meson.build` と `main.c` の 2 か所にある → meson の `configure_file` / `-DAPP_VERSION` で 1 か所にまとめたい
- Telnet は NAWS (端末サイズ通知) も TTYPE も無い。断るだけ
- 文字コードは UTF-8 だけ (Shift_JIS / EUC-JP の変換が無い。VTE の `vte_terminal_set_encoding` は非推奨)
- 改行コード (CR/CRLF) の送受信設定、ローカルエコー、BS/DEL の切り替えが無い
- `tcp_connect` は同期接続 (最大 15 秒 UI が止まる)。非同期にしたい (Telnet でのみ使用)
- シリアルの送信は EAGAIN のとき `usleep(1000)` で待つだけ
- タブや複数ウインドウ、接続リスト (ttpmenu 相当)、TTL マクロ、X/Y/ZMODEM は未実装
  (Mac 版の `macos/Sources/CTeraFile` は C なので、ファイル転送には使えるかもしれない)
- deb は amd64 だけ。arm64 (Raspberry Pi など) が要るなら CI に matrix を足す
- deb を git に入れているので履歴が大きくなる。Releases だけにするか、ユーザーと相談
- GitHub Actions で Node.js 20 の非推奨の警告が出ている (`actions/checkout@v4`, `upload-artifact@v4`)。動作には影響なし

## ユーザーの好み・決まりごと

- 返事は日本語、短く
- 変更したら commit + push + deb + リリースまでやることが多いが、**push・リリース・タグ削除はユーザーに言われてから**
- 既存のコメントを消さない。コードのコメントは日本語
- 命名やスタイルは既存のコードに合わせる (GTK/GLib の C、4 スペースのインデント、`snake_case` の関数)
