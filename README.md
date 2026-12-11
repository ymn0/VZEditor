# VZ Editor
<p align="center">
<img alt="README.DOCr" src="./images/image_01.png">
</p>

この度、VZ Editor Ver1.6を、オープンソース・ソフトウェアとして公開する運びとなりました。快諾して頂けた中村満氏に感謝いたします。古き良き(?)MS-DOSの時代に思いを馳せて頂ければ幸いです。

[長い［謝辞］ 中村満](./from_vc.md)

## コンテンツ

- **VZ-PC98**<br>
PC-9800、J-3100版のマスターディスクです。
- **VZ-IBM**<br>
DOS/V、AX、PS/55、US版のマスターディスクです。
- **SRC**<br>
ソースファイルです。<br>
※ 公開の時点では、ビルドする(フリーの)アセンブラ・リンカを見つけられていません。<br>
※ 16bit MS-DOS向けアセンブリのため、64bit版Windowsでは直接実行できません(NTVDMが存在しないため)。
- **WinVZEditor**<br>
VZ Editorの操作体系を踏襲した、モダンなコンソールアプリへの移植版です。C言語による新規実装で、`SRC`のアセンブリをそのまま翻訳したものではありません。<br>
**WindowsとLinuxの両方で動きます。** 同じソースから、WindowsではWin32コンソールAPIを使う`vzwin.exe`、Linuxではtermios+ANSIエスケープを使う`vz`が生成されます。OSに依存する部分は`src/platform/`以下に分かれており、それ以外はすべて共通です。<br>
マルチファイル・ウィンドウ分割、カット&ペーストと矩形ブロック、正規表現検索・置換、ファイラー(第5章)、VZマクロ言語(第11章)とキーボードマクロ、Shift-JIS(CP932)・EUC-JP・ISO-2022-JPの直接読み書きに対応しています。キー割り当てはマニュアル付録Aのコマンド一覧に沿っています。詳細は[WinVZEditor/README.md](./WinVZEditor/README.md)を参照してください。
- **Manual**<br>
マニュアルをMarkDown文書化したものです。<br>
※ 10.6「30行BIOS」と、巻末の「INDEX」は含まれません。
- **FDImage**<br>
エミュレータ用のFDイメージ(ベタ形式)です。
- **VZ157**<br>
Ver1.57です。最終的にはVer1.59Hまでアップデートされたようです。
- **Magazine**<br>
**PC Power**誌に連載された「楽しいプログラミング」です。(全7回)

## エミュレータ

- 画面キャプチャ等、PC-9801のエミュレータは、[Neko Project II x64](https://www.yui.ne.jp/np2/)を使用させて頂きました。
- DOS/V版のエミュレータは、[DOSVAXJ3](https://www.nanshiki.co.jp/software/dosvaxj3.html)が、PC-DOSを用意する必要が無く簡単です。

## マクロ

<p align="center">
<img alt="GAME.DEF" src="./images/image_02.png">
</p>

VZ Editorは、ユーザの皆様によって本当に沢山のマクロが作成されましたが、作者と連絡を取れない関係でここには掲載できないのが残念です。
**VZ倶楽部**に収録されたマクロは手元にありますので、後日掲載できるように、**Macros**フォルダを用意しました。

### ドラゴン・シーク２

https://github.com/user-attachments/assets/10da2571-1104-4342-a9ef-43c8dd2654c3

なんと、VZマクロでドラクエ風RPGを作っちゃった人がいました！Ver1.6は互換性の問題で動かないようなので、Ver1.5Xが必要です。作者の斉木浩三様、もしここを読まれましたら、c_mos@twitter までご連絡ください。ぜひ掲載したいので。

## マニュアルカバー

Ver1.0と1.6は、磯崎健一氏の作画。Ver1.5は素材の候補から選びました。寄り添っている親子のようでお気に入りです。

### Ver1.0/1.5

<p align="center">
<img alt="VZ1.0カバー" width="360px" src="./images/manual_10.jpg"> <img alt="VZ1.5カバー" width="360px" src="./images/manual_15.jpg">
</p>

### Ver1.6

<p align="center">
<img alt="VZ1.6カバー表" width="360px" src="./images/manual_16f.jpg"> <img alt="VZ1.6カバー裏" width="360px" src="./images/manual_16b.jpg">
</p>
