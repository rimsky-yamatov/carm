# Prism (vendored)

Snapshot of https://github.com/ruby/prism at tag `v2.3.0`
(commit 4bedf785f846db35df6e152ee9a369415b0308cf), MIT licensed (see `LICENSE.md`).

`include/` and `src/` are copied after running `ruby templates/template.rb`, so the
generated sources (`ast.h`, `node.c`, `serialize.c`, ...) are checked in and building
carm needs no Ruby. To update: clone the new tag, run the template step, replace
`include/` and `src/`, and update this file.
