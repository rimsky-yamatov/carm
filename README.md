# carm

An ahead-of-time compiler for Ruby that produces a single, self-contained executable.

- Written in C11.
- Parser: [Prism](https://github.com/ruby/prism) (vendored in `third_party/prism`, generated sources included, no Ruby needed to build).
- Backend: [Raicho](https://github.com/raicho-ir/raicho) IR (git submodule in `vendor/raicho`). No LLVM.
- Runtime: C, compiled by [rcc](https://github.com/raicho-ir/rcc) (git submodule in `vendor/rcc`).
- Goal: compile Ruby programs together with the gems they use into one executable.

## Status

**Milestone 1b (in progress).** Supported today:

- Integer (64-bit) literals and arithmetic with Ruby semantics (`/` floors, `%` takes the sign of the divisor), comparisons, `true` / `false` / `nil`, `&&` `||` `!` `and` `or`
- local variables and `+=` style assignment; a variable that holds different types becomes a dynamic value
- `if` / `elsif` / `else` / `unless` (also as modifiers and as expressions), ternary, `while` / `until`, `break` / `next`
- methods with required parameters (compiled once per tuple of argument types), `return`, recursion
- Strings (literals, `#{}` interpolation, `+`, `*`, `<<`, `==`, `<`, `length`, `[]`), Arrays (literals, `[]`, `[]=`, `<<`, `length`, `first`, `last`, nested),
  Symbols (`:name`), Hashes (`{a: 1, "b" => 2}`, `[]`, `[]=`, `Hash.new(0)`, `h[k] += 1`, `h[k] ||= []`), `puts` / `print` / `p`
- builtin methods called by name on those types (`upcase`, `split`, `join`, `sort`, `include?`, `keys`, `merge`, `fetch`, `to_sym`, `is_a?`, ...), `**`, ranges (`(1..n).to_a`)
- classes: `class Foo < Bar`, `initialize`, instance variables, `attr_reader` / `attr_writer` / `attr_accessor`, `self`, optional
  arguments, `super`, class methods (`def self.x`), constants inside classes, operators defined in a class (`+`, `==`, `<=>`, `[]`, ...),
  `to_s` / `inspect` used by `puts` / `p`, `is_a?`, `.class`, `respond_to?`, `send`
- `case` / `when` (literals, several values, integer ranges, classes such as `Integer`, `case` without a subject)
- blocks: `times`, `upto`, `downto`, `each`, `each_with_index`, `map`, `select`, `reject`, `inject`, `loop`, on arrays, hashes and integer ranges
  (`(1..n)`); also `each_with_object`, `sort_by`, `min_by`, `max_by`, `group_by`, `sum`, `count`, `any?`, `all?`, `find`, with closures over the surrounding variables; user methods that `yield` (and `block_given?`)
- exceptions: `raise`, `begin` / `rescue` / `else` / `ensure`, `retry`, `rescue` modifiers and `rescue` in a `def`; your own exception classes
- modules with `include` and `super`; `Comparable`; `Enumerable` for classes that define `each`
- a garbage collector (non-moving mark & sweep, conservative stack scan) in the C runtime

Programs that only use Integers and literal strings need no runtime and link with Raicho alone; the rest link
the runtime library (see "Linker backends"). Everything unsupported is rejected with a located error rather than
miscompiled. Known gaps: Integer overflow aborts (no bignum); only `raise` and Integer division by zero can be rescued (other runtime errors such as NoMethodError still abort); `return` inside `begin ... ensure` is rejected; in classes, only `each` may `yield`, and `Enumerable` runs `each` to the end first (so an endless `each` does not work); no `extend` / `prepend`, floats or string formatting yet; `proc` / `lambda` / `&block` are not supported.
Output is checked against the reference Ruby implementation. See [docs/DESIGN.md](docs/DESIGN.md).

## Build

```
git clone --recurse-submodules https://github.com/rimsky-yamatov/carm.git
cd carm
make          # build/carm, build/raicho, build/rcc and build/libcarmrt.a
make check    # test suite
```

Requirements: a C11 compiler and make to build carm itself. The programs it produces are static ELF files for Linux x86-64
and need nothing at run time. Building programs needs no C compiler either (`native` / `builtin` linkers).

Windows executables (cross-compiled from Linux): `carm build --target windows prog.rb` writes `prog.exe` (PE32+, console).
This is experimental: the files are produced and are valid PE images, but they could not be run during development
(the Wine available in the build container fails on every Windows executable, including Raicho's own samples).

## Usage

```
carm build [-o OUT] FILE.rb    compile to a single executable
carm run FILE.rb               build to a temporary file and run it
carm ir FILE.rb                print the generated Raicho IR
carm linkers                   list linker backends and whether they are available
```

Linker backends (`--linker NAME` or `$CARM_LINKER`):

| name | what it does |
|------|--------------|
| `builtin` | Raicho's own linker: a static executable without a C library. Default for programs that need no runtime. |
| `cc` | Raicho object + the rcc-built runtime library, linked by the system C compiler (`-static` when possible). |
| `native` | rcc alone: the runtime (precompiled to Raicho IR) is linked with the program using rcc's own C library. No system C compiler, assembler, linker or libc needed. Linux x86-64. Default for programs that need the runtime. |

```
$ cat fib.rb
def fib(n)
  n < 2 ? n : fib(n - 1) + fib(n - 2)
end
puts fib(30)
$ build/carm build fib.rb && ./fib
832040
```

`carm` finds the Raicho CLI through `$CARM_RAICHO`, then next to the `carm` binary, then `$PATH`.

## License

MIT. Prism is MIT (`third_party/prism/LICENSE.md`); Raicho is Apache-2.0 OR MIT.
