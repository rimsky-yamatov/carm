# carm 設計メモ

## 目標
Ruby の AOT コンパイラ。既存の gem を含めて単一の実行ファイルにする。実装は C、LLVM は使わない。

## パイプライン

```
.rb → Prism(構文解析) → 名前解決 + gem 探索 → 型推論 → Raicho IR
   → raicho opt → ランタイム IR と link → raicho exe → 単一バイナリ
```

## 方針

- **パーサ**: Prism(`third_party/prism`)。生成済みソースを取り込み済みで、ビルドに Ruby は不要。
- **バックエンド**: Raicho(`vendor/raicho` サブモジュール)。x86-64 / AArch64 / RISC-V 64、ELF / PE / Mach-O。
- **ランタイム**: C で書く(`runtime/`)。オブジェクトモデル、GC、String / Array / Hash、Fiber など。
  rcc(github.com/raicho-ir/rcc)は Raicho 上の C99/C11 コンパイラで、Lua や QuickJS をコンパイルできる実績がある。
  ランタイムは rcc で `.o` にし、carm が出す IR は `raicho cc` で `.o` にして、最後にリンクする。
  実験で、IR 側の `.o` と rcc 製の C ランタイム(malloc / printf を使用)を `cc -static` でリンクし、
  単一の静的実行ファイルが動くことを確認した(rcc の `-static` は無視されて動的リンクになるため、
  最終リンクは carm が `cc -static` を呼ぶ)。
  Raicho 内蔵リンカの libc なしの実行ファイルは M0 / M1a の範囲で使い、ランタイムが入る段階からはこの経路に移る。
  将来、システムの C ツールチェーンへの依存をなくすなら、musl を rcc でコンパイルして同梱する。
- **GC**: Raicho にスタックマップがないため、最初は保守的スタックスキャンの mark-sweep。
- **値表現**: CRuby と同様のタグ付き 64bit。型が確定する箇所は Integer / Float を直接演算し、それ以外はインラインキャッシュ付き動的ディスパッチ。
- **gem の束ね**: `Gemfile.lock` から全 gem を解決し、`require` を静的に追跡して IR 化する。文字列を組み立てる動的 require は候補ファイルを同梱して実行時に解決する。
- **eval**: 実行ファイルに Prism + carm フロントエンド + Raicho JIT(現状 x86-64 Linux のみ)を埋め込む。
- **C 拡張 gem**: CRuby C API の主要部分を自前で提供し、静的リンクする。最後に着手する。

## リンカの差し替え構成

生成コードが依存するのは `runtime/include/carm_rt.h` の関数だけ(現状は `rt_write` / `rt_exit`)。
最終リンクは `src/link.c` のバックエンド表で選ぶ。

| backend | 内容 |
|---------|------|
| builtin | Raicho 内蔵リンカ(`raicho exe`)。`rt_write` / `rt_exit` は Raicho が提供する。libc なしの静的実行ファイル。 |
| cc | `raicho cc` の `.o` と、rcc で作った `libcarmrt.a` をシステムの C コンパイラでリンクする(まず `-static`、駄目なら動的)。 |
| native | 予約。Raicho / rcc が C ライブラリを自力でリンクできるようになったら、この 1 エントリを実装して既定にする。 |

`link_auto` は、ランタイムを必要としないプログラムなら builtin、必要なら native → cc の順に選ぶ。
OS 依存部分は `runtime/src/platform_<os>.c` に分け、`libcarmrt.a` に入れる。現状は POSIX(libc の薄いラッパ)のみ。

### Windows 向けの方針(未実装)
Raicho の PE リンカは kernel32 と `dll名!関数名` のインポートを自力で解決するため、cc なしで作れる見込み。
`platform_win32.c` を kernel32(`VirtualAlloc` / `WriteFile` / `ExitProcess`)で書き、builtin 系で完結させる。
実機 Windows(または Wine)で検証できてから入れる。ドライバ側(`/proc/self/exe`、`posix_spawn`、`mkdtemp`)も Windows 用の抽象化が要る。

## マイルストーン

| # | 内容 | 状態 |
|---|------|------|
| 0 | `puts "hello"` が単一バイナリになる(骨組み、CI) | 完了 |
| 1a | 型付きの部分集合(Integer/真偽値、ローカル変数、if/while、メソッド定義) | 完了 |
| 1b | ランタイム: 値表現、GC、String / Array / Hash、ブロック、例外、クラス | 未着手 |
| 2 | 構文の全対応(ruby/spec で検証) | 未着手 |
| 3 | gem の束ね | 未着手 |
| 4 | eval、型推論による最適化 | 未着手 |
| 5 | C API | 未着手 |

## 既知の制約(M1a)
- Integer は 64bit。オーバーフローは Bignum にならずエラー終了する。
- 文字列は `puts` / `print` のリテラル引数のみ。配列・ハッシュ・ブロック・クラスは未対応。
- 型は静的に決まる範囲のみ(変数の型は不変、メソッド引数は Integer、戻り値は Integer / 真偽値 / nil のいずれか一つ)。
- 条件分岐の中でしか代入されていない変数を外で読むと(Ruby では nil になる)コンパイルエラーにする。
- 出力は Linux x86-64 の静的 ELF。

## 実装メモ
- Raicho IR ではブロック引数は自分のブロック内でしか見えないため、結合ブロックの値は `add 0` でコピーして使う。
- ローカル変数はスタックスロットに置き、Raicho の mem2reg に SSA 化させる。
- 演算は `carm_add` などの小関数にまとめ(オーバーフロー・ゼロ除算の検査、Ruby の切り捨て除算)、インライン化に任せる。
