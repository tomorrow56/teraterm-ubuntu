# Tera Term Ubuntu

[teraterm-mac](https://github.com/teraterm-mac/teraterm-mac) と同じ考え方で、
Tera Term の主要な使い方を Ubuntu 向けに作り直した端末アプリです。
Windows 版のソースを移植したものではなく、GTK + VTE で新規に実装しています。

> TeraTerm Project の製品ではありません。

## できること (v0.1)

| 機能 | 内容 |
|---|---|
| 接続 | SSH (システムの `ssh` を使用、ユーザー名・ポート・秘密鍵指定) / Telnet (最小限の IAC ネゴシエーション) / 生 TCP / シリアルポート (`/dev/ttyUSB*` 等、ボーレート・データ長・パリティ・ストップビット) |
| 端末 | VTE による VT100/xterm 互換 (256 色、代替画面、スクロールバック 10000 行) |
| 操作 | Ctrl+Shift+C/V でコピー/貼り付け、マウス自動非表示 |
| 設定 | 前回使った接続先を `~/.config/tera-term-ubuntu/config.ini` に保存 |

まだないもの: TTL マクロ、X/Y/ZMODEM などのファイル転送、
文字コード変換 (現在 UTF-8 固定)、接続リスト (ttpmenu 相当)、ログ保存。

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
    main.c            アプリ本体・ウインドウ・接続の振り分け
    connect_dialog.c  「新しい接続」ダイアログ (SSH/Telnet/TCP/シリアル)
    fd_session.c      fd ↔ VTE のブリッジ + Telnet 最小ネゴシエーション
    serial.c          シリアルポート (termios)
    tcp.c             TCP 接続
    config.c          前回設定の保存/読み込み
    session.h         共通型 (ConnParams など)
  data/tera-term-ubuntu.desktop
```

## 設計メモ

- SSH/Telnet の系統は 2 通りあります。SSH は VTE の pty に `ssh`
  コマンドを直接 spawn するので、パスワード入力・ホスト鍵確認・
  ControlMaster など `ssh` の機能がそのまま使えます。
- Telnet / 生 TCP / シリアルは pty を介さず、fd を `FdSession` で
  VTE に直結しています (キー入力 → fd 書き込み、fd 受信 → `vte_terminal_feed`)。
- シリアル受信はノンブロッキング fd + `g_io_add_watch` で、
  スレッドは使っていません。
