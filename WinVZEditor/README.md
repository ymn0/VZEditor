# WinVZEditor

VZ Editor をモダンな Windows ネイティブ・コンソールアプリとして再実装したものです。`SRC/` 以下にあるオリジナルの 16bit x86 アセンブリ (MASM/TASM 向け, MS-DOS の実メモリモード専用) は、64bit 版 Windows では OS レベルで実行できません (NTVDM が存在しないため)。このディレクトリは、その資産をそのまま移植するのではなく、VZ Editor の操作体系にならって Win32 コンソール API の上に一から書き直したものです。

## できること (v0.1 時点)

マニュアル (`Manual/CHAP02.md` 2.3〜2.8節) に記載された基本操作のうち、以下を実装しています。

- カーソル移動: 矢印キー / Home・End / PgUp・PgDn / Shift+←→ (単語移動) / Ctrl+←→ (行頭行末) / Ctrl+↑↓ (画面上端下端) / Ctrl+Home・End (ファイル先頭末尾)
- 文字入力・削除: 通常入力, Enter (改行) / Shift+Enter (行挿入), BS・DEL, Shift+BS・DEL (単語削除), Ctrl+BS・DEL (行頭・行末まで削除), Ctrl+U (削除文字の復活)
- カット&ペースト: Ctrl+B (ブロック指定), Ctrl+Y (行・ブロック削除), Ctrl+J (復元), Ctrl+K K (記憶), Ctrl+K C (複写)
- 検索: Ctrl+Q F (検索文字列設定), Ctrl+C (前方検索), Ctrl+R (後方検索), Ctrl+L (カーソル位置の単語を検索文字列に)
- ファイル操作: ESC S (保存) / ESC O (別ファイルを開く) / ESC N (新規) / ESC Q, ESC C (終了、未保存の変更があれば確認)
- Insert キーで挿入/上書きモード切替、ステータスラインにファイル名・カーソル位置・モードを表示
- UTF-8 テキストの読み書き (保存時は CRLF)、日本語などの全角文字の表示幅を考慮した描画

## まだ実装していないこと

オリジナルの VZ Editor が持つ機能のうち、以下は今回のスコープ外です (今後の拡張候補)。

- マルチファイル編集・ウインドウ分割 (F2/F3/F4)
- マクロ機能 (`SRC/MACRO.ASM` 相当)、キーカスタマイズ (`VZ.DEF`)
- 正規表現検索・置換、矩形ブロック
- DOS コマンドライン実行 (ESC E)
- Shift-JIS など UTF-8 以外の文字コードの直接読み書き (必要なら変換して開いてください)
- 直前のコマンド再実行 (オリジナルの Ctrl+[)
- Undo は「直近に削除した文字を復元する」Ctrl+U のみで、一般的な Undo/Redo スタックはありません

## ビルド方法

Windows 上で MSVC (Visual Studio の "Desktop development with C++") または MinGW-w64 があれば、CMake でビルドできます。

```powershell
cmake -S WinVZEditor -B WinVZEditor\build
cmake --build WinVZEditor\build --config Release
```

`WinVZEditor\build\Release\vzwin.exe` (MSVC) または `WinVZEditor\build\vzwin.exe` (MinGW) が生成されます。MSVC の場合は Developer Command Prompt から `cl` が使える状態で実行してください。

コンパイラを直接使う場合:

```powershell
# MSVC
cl /std:c11 /W4 /utf-8 src\main.c src\editor.c src\fileio.c src\screen.c src\input.c src\strutil.c /Fe:vzwin.exe

# MinGW-w64
gcc -std=c11 -Wall -Wextra -O2 src\main.c src\editor.c src\fileio.c src\screen.c src\input.c src\strutil.c -o vzwin.exe -mconsole
```

このリポジトリの開発環境 (Linux) では、`x86_64-w64-mingw32-gcc` / `i686-w64-mingw32-gcc` によるクロスコンパイルで `-Wall -Wextra -Werror` 付きのビルド確認、および CMake + MinGW ツールチェインファイルでのビルド確認を行い、有効な Windows PE32/PE32+ 実行ファイルが生成されることを確認しています (実機の Windows コンソールでの動作確認は行っていません)。

## 使い方

```powershell
vzwin.exe [ファイル名]
```

引数を省略すると空の新規バッファで起動します。既存ファイルを指定すると読み込み、存在しなければ新規ファイルとして開きます。

## 実装メモ

- `src/editor.c` / `src/editor.h`: UTF-8 の行配列によるテキストバッファ、カーソル移動、編集コマンド、カット&ペースト、検索。オリジナルの `SRC/TEXT.ASM` `SRC/LEDIT.ASM` `SRC/CORE.ASM` などが持つ Shift-JIS バイト列・セグメント相対ポインタの操作をそのまま移植したものではなく、マニュアルに書かれた「振る舞い」を踏襲して書き直しています。
- `src/screen.c`: Win32 コンソールへの描画。`CHAR_INFO` グリッドではなく行単位の `WriteConsoleW` + `SetConsoleCursorPosition` で描画し、全角文字は表示幅 2 として手動でパディングしています。
- `src/input.c`: `ReadConsoleInputW` によるキー入力とキーバインドのディスパッチ。
- `src/fileio.c`: UTF-8 前提のファイル読み書き。
- `src/strutil.c`: UTF-8 デコード/エンコードと、東アジアの文字幅判定 (簡易版)。
