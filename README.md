# carm

An ahead-of-time compiler for Ruby that produces a single, self-contained executable.

- Written in C11.
- Parser: [Prism](https://github.com/ruby/prism) (vendored in `third_party/prism`, generated sources included, no Ruby needed to build).
- Backend: [Raicho](https://github.com/raicho-ir/raicho) IR (git submodule in `vendor/raicho`). No LLVM.
- Goal: compile Ruby programs together with the gems they use into one executable.

## Status

**Milestone 0 (walking skeleton).** The whole pipeline works end to end, but the accepted
language is tiny: top-level `puts` / `print` calls whose arguments are string literals or
non-negative integer literals. Anything else is rejected with a located error rather than
miscompiled. See [docs/DESIGN.md](docs/DESIGN.md) for the plan.

## Build

```
git clone --recurse-submodules https://github.com/rimsky-yamatov/carm.git
cd carm
make          # build/carm and build/raicho
make check    # test suite
```

Requirements: a C11 compiler and make. Linux x86-64 for now (the executables are static ELF).

## Usage

```
carm build [-o OUT] FILE.rb    compile to a single executable
carm run FILE.rb               build to a temporary file and run it
carm ir FILE.rb                print the generated Raicho IR
```

```
$ cat hello.rb
puts "Hello, World!"
$ build/carm build hello.rb && ./hello
Hello, World!
```

`carm` finds the Raicho CLI through `$CARM_RAICHO`, then next to the `carm` binary, then `$PATH`.

## License

MIT. Prism is MIT (`third_party/prism/LICENSE.md`); Raicho is Apache-2.0 OR MIT.
