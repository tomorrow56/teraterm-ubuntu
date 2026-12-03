# Tera Term Ubuntu

[teraterm-mac](https://github.com/teraterm-mac/teraterm-mac) と同じ考え方で、
Tera Term の主要な使い方を Ubuntu 向けに作り直した端末アプリです。
Windows 版のソースを移植したものではなく、GTK + VTE で新規に実装しています。

> TeraTerm Project の製品ではありません。

## できること (v0.1)

| 機能 | 内容 |
|---|---|
| 接続 | SSH (システムの `ssh` を使用、ユーザー名・ポート・秘密鍵指定) / Telnet (最小限の IAC ネゴシエーション) / ローカルシェル / シリアルポート (`/dev/ttyUSB*` 等、ボーレート・データ長・パリティ・ストップビット)。複数接続はタブで切り替え |
| 端末 | VTE による VT100/xterm 互換 (256 色、代替画面、スクロールバック 10000 行、縦スクロールバー) |
| 操作 | Tera Term 風メニューバー (ファイル/編集/設定/コントロール/ヘルプ)、Ctrl+Shift+C/V でコピー/貼り付け、マウス自動非表示 |
| ログ | 「ログ記録」で受信データをファイルに保存 (全接続種別、タブごとに設定) |
| シリアル | 切断時の自動再接続、Break 送信 (コントロールメニュー) |
| 設定 | 前回使った接続先とフォントを `~/.config/tera-term-ubuntu/config.ini` に保存 |

まだないもの: TTL マクロ、X/Y/ZMODEM などのファイル転送、
文字コード変換 (現在 UTF-8 固定)、接続リスト (ttpmenu 相当)。

## ビルド (Ubuntu 22.04 / 24.04)

```sh
sudo apt install build-essential meson libgtk-3-dev libvte-2.91-dev
cd ubuntu
meson setup build
meson compile -C build
./build/tera-term-ubuntu
```

インストールする場合:

```sh
sudo meson install -C build   # /usr/local/bin と .desktop を配置
```

## 構成

```
ubuntu/
  meson.build
  src/
    main.c            アプリ本体・ウインドウ・タブ・接続の振り分け
    connect_dialog.c  「新しい接続」ダイアログ (SSH/Telnet/ローカル/シリアル)
    fd_session.c      fd ↔ VTE のブリッジ + Telnet 最小ネゴシエーション
    serial.c          シリアルポート (termios)
    tcp.c             TCP 接続
    config.c          前回設定の保存/読み込み
    session.h         共通型 (ConnParams など)
  data/tera-term-ubuntu.desktop
```

## 設計メモ

- すべての接続が `FdSession` (fd ↔ VTE のブリッジ) です。
  キー入力 → fd 書き込み、fd 受信 → `vte_terminal_feed`。
- SSH は自前の `VtePty` に `ssh` コマンドを spawn し、その pty マスター
  を fd セッションにするので、パスワード入力・ホスト鍵確認などがそのまま
  使え、受信ログも他の接続と同じ仕組みで取れます。
- Telnet はソケット fd、シリアルは termios 設定したデバイス fd。
- 各接続は GtkNotebook のタブで管理し、接続状態はタブごとの `Session` が持つ。
- シリアル受信はノンブロッキング fd + `g_io_add_watch` で、
  スレッドは使っていません。
