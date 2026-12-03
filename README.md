# Tera Term Ubuntu

**Tera Term の Ubuntu 版です。** シリアル通信・SSH・Telnet・ローカルシェルが Ubuntu で使える端末アプリです。GTK + VTE で新規に実装しています (Windows 版のソースを移植したものではありません)。

> **Tera Term Ubuntu は、[teraterm-mac/teraterm-mac](https://github.com/teraterm-mac/teraterm-mac) (TeraTermProject/teraterm の fork) を fork し、Ubuntu 向けに作り直したものです。** Windows 版を開発している TeraTerm Project の製品ではありません。
>
> 不具合・要望は **[このリポジトリの Issues](https://github.com/tomorrow56/teraterm-Ubuntu/issues)** へお願いします。

- ダウンロード: **[Releases](https://github.com/tomorrow56/teraterm-Ubuntu/releases)** から `tera-term-ubuntu_<版>_amd64.deb` を取得
- ソース: [`ubuntu/`](ubuntu/) (C / GTK3 / VTE)
- 対応: Ubuntu 22.04 / 24.04 (amd64)

## インストール

```sh
sudo apt install ./tera-term-ubuntu_<版>_amd64.deb
```

アプリメニューから「Tera Term Ubuntu」で起動できます。

## できること

| 機能 | 内容 |
|---|---|
| 接続 | シリアルポート / SSH (システムの `ssh` を使用、ユーザー名・ポート・秘密鍵指定) / Telnet / ローカルシェル。複数接続はタブで切り替え |
| 端末 | VTE による VT100/xterm 互換 (256 色・TrueColor、スクロールバック 10000 行、縦スクロールバー) |
| メニュー | Tera Term 風メニューバー (ファイル/編集/設定/コントロール/ヘルプ) |
| ログ | 受信データをファイルに保存 (全接続種別) |
| シリアル | ボーレート・データ長・パリティ・ストップビット、切断時の自動再接続、Break 送信 |
| 設定 | 前回の接続先・フォントを `~/.config/tera-term-ubuntu/config.ini` に保存 |

まだないもの: TTL マクロ、X/Y/ZMODEM などのファイル転送、文字コード変換 (現在 UTF-8 固定)、接続リスト (ttpmenu 相当)。

詳しくは [ubuntu/README.md](ubuntu/README.md) を見てください。

## ビルド

```sh
sudo apt install build-essential meson libgtk-3-dev libvte-2.91-dev
cd ubuntu
meson setup build && meson compile -C build
./build/tera-term-ubuntu
./packaging/build-deb.sh   # dist/ に .deb を作る
```

`ubuntu/**` への push で GitHub Actions が .deb をビルドします。

## このリポジトリについて

- **`ubuntu/`** — Tera Term Ubuntu (このプロジェクト)
- **`macos/`** — 元になった Tera Term Mac (Swift / AppKit。MIT License)
- それ以外 — 元の Tera Term (Windows 版) のソース。元のライセンス ([LICENSE.md](LICENSE.md), BSD 3-Clause) のまま
  - 元の README は [README.teraterm.md](README.teraterm.md) にあります
