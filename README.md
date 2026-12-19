# carm

An ahead-of-time compiler for Ruby that produces a single, self-contained executable.

- Written in C11.
- Parser: [Prism](https://github.com/ruby/prism) (vendored in `third_party/prism`, generated sources included, no Ruby needed to build).
- Backend: [Raicho](https://github.com/raicho-ir/raicho) IR (git submodule in `vendor/raicho`). No LLVM.
- Runtime: C, compiled by [rcc](https://github.com/raicho-ir/rcc) (git submodule in `vendor/rcc`).
- Goal: compile Ruby programs together with the gems they use into one executable.

## Status

**Milestone 1a: a statically typed subset.** Supported today:

- Integer (64-bit) literals and arithmetic with Ruby semantics (`/` floors, `%` takes the sign of the divisor), comparisons, `true` / `false` / `nil`, `&&` `||` `!` `and` `or`
- local variables and `+=` style assignment
- `if` / `elsif` / `else` / `unless` (also as modifiers and as expressions), ternary, `while` / `until`, `break` / `next`
- methods with required Integer parameters, `return`, recursion, `puts` / `print` of Integers and string literals

Everything else is rejected with a located error rather than miscompiled. Known gaps: Integer
overflow aborts the program (no bignum yet), and there are no strings, arrays, blocks or classes
yet. Output is checked against the reference Ruby implementation. See [docs/DESIGN.md](docs/DESIGN.md).

## Build

```
git clone --recurse-submodules https://github.com/rimsky-yamatov/carm.git
cd carm
make          # build/carm, build/raicho, build/rcc and build/libcarmrt.a
make check    # test suite
```

Requirements: a C11 compiler and make. Linux x86-64 for now (the executables are static ELF).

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
| `native` | Reserved for a Raicho/rcc linker that links C libraries itself. Not available yet. |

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
