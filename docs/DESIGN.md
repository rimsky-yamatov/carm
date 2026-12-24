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
| native | rcc 単独。ランタイムを IR(`build/rt/*.rchb`)に事前コンパイルしておき、プログラムの IR と一緒に `rcc -frcc-libc` でリンクする。rcc 自前の libc(`build/libc.a`)を使うので、システムの C コンパイラ・アセンブラ・リンカ・libc が要らない。 |

`link_auto` は、ランタイムを必要としないプログラムなら builtin、必要なら native → cc の順に選ぶ(`--target windows` のときは native のみ)。
OS 依存部分は `runtime/src/platform_<os>.c` に分け、`libcarmrt.a` に入れる。現状は POSIX(libc の薄いラッパ)のみ。

### Windows 向け(実験的)
2026-12-22 の rcc で、`--target windows` のクロスビルドが通るようになった(`build/rt-windows/*.rchb`)。Windows の PE では `rt_write` / `rt_exit` を Raicho のリンカが kernel32 で提供するため、プラットフォーム層は使わない。
PE ファイルが作られること(`file` で PE32+ と確認)までは確認した。実行の検証は、この環境の Wine が Raicho 自身のサンプルでも落ちるため未完了。

### (旧メモ)Windows 向けの方針
Raicho の PE リンカは kernel32 と `dll名!関数名` のインポートを自力で解決するため、cc なしで作れる見込み。
`platform_win32.c` を kernel32(`VirtualAlloc` / `WriteFile` / `ExitProcess`)で書き、builtin 系で完結させる。
実機 Windows(または Wine)で検証できてから入れる。ドライバ側(`/proc/self/exe`、`posix_spawn`、`mkdtemp`)も Windows 用の抽象化が要る。

## マイルストーン

| # | 内容 | 状態 |
|---|------|------|
| 0 | `puts "hello"` が単一バイナリになる(骨組み、CI) | 完了 |
| 1a | 型付きの部分集合(Integer/真偽値、ローカル変数、if/while、メソッド定義) | 完了 |
| 1b-1 | ランタイム: 値のタグ表現、GC、String / Array、動的な変数、メソッドの型別特殊化 | 完了 |
| 1b-2 | ブロック(`each` / `map` / `times` / `inject` / `loop` など、`yield`) | 完了 |
| 1b-3 | Symbol、Hash、組み込みメソッドの名前呼び出し、ブロックのイテレータの拡張 | 完了 |
| 1b-4 | `case` / `when` | 完了 |
| 1b-5 | Float、文字列の書式、`proc` / `lambda` | 未着手 |
| 1b-6 | クラス(継承、`super`、インスタンス変数、`attr_*`、クラスメソッド、演算子の定義) | 完了 |
| 1b-7 | モジュール(`include` / `Comparable` / `Enumerable`)、例外 | 完了 |
| 1b-8 | `Struct`、ブロックを受け取るメソッドのオブジェクト版、Float | 未着手 |
| 2 | 構文の全対応(ruby/spec で検証) | 未着手 |
| 3 | gem の束ね | 未着手 |
| 4 | eval、型推論による最適化 | 未着手 |
| 5 | C API | 未着手 |

## ランタイムとコード生成(M1b-1)

- **値表現**: 63bit の Integer をタグ付き(下位 1bit)、`false`=0 / `nil`=8 / `true`=16、ヒープオブジェクトは 8 バイト境界のポインタ(`runtime/include/carm_value.h`)。
- **GC**: 移動しない mark & sweep。ルートはスタック全体とレジスタ(`setjmp` で退避)を保守的に走査し、
  全オブジェクトのアドレス集合に一致するワードだけを生きているものとして扱う。`CARM_GC_STRESS=1` で毎回の確保時に回収する(テストで使用)。
- **静的型**: コンパイラは Int / Bool / Nil / Str / Arr / Any を静的に追う。Int は生の i64 のまま演算し、Any は動的な演算関数を呼ぶ。
- **メソッド**: 呼び出し時の引数型の組ごとに別の実体(例 `twice__i`、`twice__s`)を生成する。
- **変数**: 型が変わる変数は Any に広げ、その関数をコンパイルし直す。
- **プログラムの分類**: ランタイムを使わないプログラムは Raicho 内蔵リンカだけで作る。使うものは `cc` リンカ(libcarmrt.a)に切り替わる。

### ブロック(M1b-2)
- **展開方式**: ブロックはクロージャオブジェクトにせず、その場に展開する。`a.each { ... }` は囲む関数の中のループになり、
  ブロックの本体はそのループの中でコンパイルされる。外側の変数をそのまま読み書きできるので、クロージャと同じ意味になり、実行時の仕組みも要らない。
- **スコープ**: 変数は「スコープ番号」を持つ。ブロックは新しいスコープを作り、パラメータは外の同名変数を隠す(ブロックの外では見えなくなる)。
- **`yield`**: ブロックを受け取るユーザー定義メソッドは、呼び出し位置に展開する。メソッド本体からは自分のスコープだけが見え、
  `yield` に来ると呼び出し元のスコープでブロックを展開する。`return` はメソッドの出口ブロックへの分岐になる。
  展開の深さには上限があり、ブロックを受け取る再帰メソッドは未対応。
- **イテレータ**: 配列は `carm_rt_len` / `carm_rt_index` のインデックスループ、整数の範囲と `times` は数えるだけのループになる。
  `map` / `select` / `reject` / `inject` のブロックの中の `break` / `next` は未対応。
- **戻り値の型**: メソッドの戻り値の型が食い違うときは、すべて動的な値にしてコンパイルし直す(変数の型の広げ直しと同じ仕組み)。

### Symbol と Hash(M1b-3)
- **Symbol**: 即値(`id << 8 | 0x0c`)で、名前は実行時の表で intern する(`runtime/src/hash.c`)。
- **Hash**: 挿入順を保つ(エントリ配列 + オープンアドレスの索引)。キーの等価は `==`(文字列は内容、配列は要素ごと)。`Hash.new(x)` の既定値に対応。
  `inspect` は Ruby 3.4 以降の書式(`{name: "x", "k" => 1}`)で、テストの期待値はそれに合わせて手書きしている(`tests/rt/hash_inspect`)。
- **名前による呼び出し**: `upcase` / `split` / `keys` など、コンパイル時に特別扱いしないメソッドは
  `carm_rt_send0/1/2(レシーバ, :名前, 引数...)` で実行時に振り分ける(`runtime/src/methods.c`)。結果は動的な値になる。
- **反復**: Hash と型の分からない値(`Any`)は `carm_rt_iter_len` / `carm_rt_iter_at` で反復し、要素が配列なら
  ブロックの `|a, b|` に分解する(`carm_rt_splat`)。`select` / `reject` は元のコレクションの種類(配列か Hash)で結果を作る。
- **早期終了**: `any?` / `all?` / `find` は結果を入れる隠し変数と出口への分岐で作り、ブロックが不要な要素を評価しない。

### `case` / `when`(M1b-4)
`when` の条件は、リテラルは `==`、整数の範囲は範囲判定(`carm_rt_range_eqq`)、定数(`Integer` など)は `is_a?` で判定し、
主語のない `case` は各条件の真偽をそのまま使う。分岐の値の型が食い違う場合(`nil` を含む、`else` なしなど)は、全分岐を動的な値にしてコンパイルし直す。

### クラス(M1b-6)
- **実行時の表現**: クラスとインスタンスはヒープオブジェクト(`T_CLASS` / `T_OBJECT`)。クラスは定数表に登録され(GC のルート)、メソッド表
  (名前の Symbol → コンパイル済み関数のアドレス、または `attr_*` の読み書き)を持つ。インスタンス変数は、コンパイル時に名前ごとに振った整数 ID をキーにした
  小さな配列(`runtime/src/classes.c`)。
- **メソッドの形**: クラスのメソッドは、`(self, 引数...)` をすべて動的な値で受け取り動的な値を返す関数として 1 つだけコンパイルする(引数の型ごとの特殊化はしない)。
  `def` の位置で `carm_rt_def_method(クラス, 名前, 関数のアドレス, 最小引数数, 最大引数数)` を実行して登録する。省略可能な引数は「未指定」マーカー(`V_UNDEF`)で
  受け取り、関数の先頭で既定値を計算する。
- **呼び出し**: `obj.foo(...)` は `carm_rt_send*` / `carm_rt_sendv`(引数 3 個以上は配列で渡す)でメソッド表を引く。`Foo.new` は `initialize` を呼ぶ。
  `super` は、そのメソッドを定義したクラスの親から探す(`carm_rt_super`)。メソッド内の名前だけの呼び出し(`helper(x)`)は、クラスが
  そのメソッドを持つとコンパイル時に分かれば `self` への送信になる。
- **演算子と組み込みの連携**: `+` `-` `*` `/` `%` `<` `==` `<=>` `[]` `[]=` `<<` `length` `size` `empty?` `to_s` `inspect` は、オブジェクトならユーザー定義メソッドを呼ぶ
  (`sort` / `min` / `max` / `==` なども `<=>` / `==` を使う)。
- **未対応**: `include` / `extend` / モジュール、入れ子のクラス、`Struct`、`method_missing`、クラス変数(`@@x`)、可視性の強制(`private` は無視する)、
  ブロックを受け取るメソッドをオブジェクトに対して呼ぶこと(ブロックは呼び出し位置に展開する方式のため、クロージャオブジェクトが要る)。

### 最新の Raicho / rcc で分かったこと(2026-12-21 時点)
- rcc に x86-64 のインライン・アセンブラ(自前のアセンブラ)が入り、`syscall` を C から直接呼べるようになった。
  実験で、libc なし・cc なしの静的 ELF(`write` / `exit_group` / `brk`)が rcc だけで作れることを確認した。
  `native` リンカ(cc に頼らない経路)の実現性が出てきた。
- 制約: レジスタを多く使う asm は "asm uses too many registers" で拒否される(6 引数の `mmap` が書けない。`brk` での確保は可能)。
  `__attribute__((naked))` は実質効かず、asm 内の `ret` は補助関数から戻るだけになる。`.s` 入力を混ぜるとシステムの cc でのリンクになる。
- (追記)その後 rcc に自前の libc が入った(`-frcc-libc`)ため、ランタイムを書き換えずに libc なしで作れるようになり、`native` リンカとして実装した。
- `__int128` の演算が使えるようになったので、Bignum の実装に使える。

### Raicho / rcc 側で見つかった問題
- **未定義シンボルの型**(Raicho で修正済み、`83747a1` 以降): ELF オブジェクトが未定義の関数シンボルを `STT_FUNC` で書くと、
  GNU ld が glibc の IFUNC(`memcpy` など)を静的リンクで誤って解決し、実行時に落ちていた。carm で報告し、Raicho 側で `STT_NOTYPE` になった。
- **rcc を clang でビルドすると `&&` の値式で IR が壊れる**(carm 側のパッチで回避): rcc を clang でビルドすると、`x = a && b;` や
  `return a == b && f();` のように `&&` の結果を値として使う式で `generated IR does not verify` になる(gcc でビルドした rcc は正常)。
  macOS など clang が既定の環境にも影響する。ランタイム(`runtime/src`)は当面、`&&` の値式を `if` の入れ子で書いて避けている。
  再現コードは `docs/rcc-clang-repro.c`。実際にこれまで落ちた形は `return a || b || c;` / `int ok = a && b;` / `if (n && !(x && y))` / `!V_IS_HEAP(v)`(`&&` を含むマクロ)など。
  ランタイムを書くときは、真偽値を値として返さず `if` の入れ子にする(CI の clang ジョブで確認される)。

- (追記 2026-12-24)上の clang の問題の原因は、rcc の `gen.c` で `begin_block` がグローバルのビルダ `B` を差し替えることだった。
  `rch_zext(B, ..., gen_cond(n))` のような呼び出しでは引数の評価順が未規定で、clang は古い `B` を先に読む。
  `patches/rcc-builder-order.patch` はビルダを作り直さず移動させる修正で、`vendor/rcc` のコピー(`build/rcc-src`)に適用してビルドする。
  上流の rcc で直ったらパッチは削除する。

## 例外とモジュール(M1b-7)

- **例外**: 巻き戻しは「保留中の例外」方式。`raise` は値を置くだけで、例外を使うプログラム(ソースに `raise` / `rescue` / `ensure` がある)では
  すべての呼び出しの直後に `carm_rt_pending` を検査し、ハンドラか関数の出口 `Lunw` に分岐する。使わないプログラムのコードは変わらない。
- **限界**: rescue できるのは `raise` と整数のゼロ除算だけ。ほかの実行時エラーは今までどおり終了し、`ensure` も実行されない。
  ランタイムが比較などでユーザーのメソッドを呼んでいる途中の例外は、そのランタイム処理が終わってから伝わる。
- **モジュール**: `carm_class` に取り込んだモジュールの配列を持ち、メソッド探索と `super` と `is_a?` は祖先の列をたどる。
- **Enumerable**: クラスの `each` の中の `yield` は値を収集配列に積む。反復やメソッド呼び出しの前に `each` を最後まで実行して配列にする。

## 既知の制約(M1b-1)
- Integer は 64bit(動的な値の中では 63bit)。オーバーフローは Bignum にならずエラー終了する。
- Float・`proc` / `lambda` / `&block` は未対応。
- `if` の両方の枝の型が食い違う式(値として使う場合)は未対応。
- 条件分岐の中でしか代入されていない変数を外で読むと(Ruby では nil になる)コンパイルエラーにする。
- 出力は Linux x86-64 の静的 ELF。

## 実装メモ
- Raicho IR ではブロック引数は自分のブロック内でしか見えないため、結合ブロックの値は `add 0` でコピーして使う。
- ローカル変数はスタックスロットに置き、Raicho の mem2reg に SSA 化させる。
- 演算は `carm_add` などの小関数にまとめ(オーバーフロー・ゼロ除算の検査、Ruby の切り捨て除算)、インライン化に任せる。
