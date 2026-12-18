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
  Raicho の実行ファイルは libc を持たず `rt_write` / `rt_exit` のみなので、libc 相当をどう用意するかが設計判断になる。
  `rcc`(github.com/raicho-ir/rcc)が C から Raicho IR を作れるなら、ランタイムも IR にして link できる。
- **GC**: Raicho にスタックマップがないため、最初は保守的スタックスキャンの mark-sweep。
- **値表現**: CRuby と同様のタグ付き 64bit。型が確定する箇所は Integer / Float を直接演算し、それ以外はインラインキャッシュ付き動的ディスパッチ。
- **gem の束ね**: `Gemfile.lock` から全 gem を解決し、`require` を静的に追跡して IR 化する。文字列を組み立てる動的 require は候補ファイルを同梱して実行時に解決する。
- **eval**: 実行ファイルに Prism + carm フロントエンド + Raicho JIT(現状 x86-64 Linux のみ)を埋め込む。
- **C 拡張 gem**: CRuby C API の主要部分を自前で提供し、静的リンクする。最後に着手する。

## マイルストーン

| # | 内容 | 状態 |
|---|------|------|
| 0 | `puts "hello"` が単一バイナリになる(骨組み、CI) | 完了 |
| 1 | コアクラス、GC、例外、ブロック | 未着手 |
| 2 | 構文の全対応(ruby/spec で検証) | 未着手 |
| 3 | gem の束ね | 未着手 |
| 4 | eval、型推論による最適化 | 未着手 |
| 5 | C API | 未着手 |

## 既知の制約(M0)
- 対応するのはトップレベルの `puts` / `print` と、文字列・非負整数リテラルのみ。
- 出力は Linux x86-64 の静的 ELF。
