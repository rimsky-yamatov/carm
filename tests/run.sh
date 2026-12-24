#!/bin/sh
# carm test runner. Usage: sh tests/run.sh   (after `make`)
#   tests/cases/NAME.rb      must compile and print exactly NAME.expected
#   tests/errors/NAME.rb     must be rejected with a located diagnostic (non-zero exit, FILE:LINE: message)
#   tests/runtime/NAME.rb    must compile, print NAME.expected, exit 1 and mention NAME.stderr on stderr
# The expected output of tests/cases comes from the reference Ruby implementation.
CARM=${CARM:-build/carm}
T=${TMPDIR:-/tmp}/carm-tests.$$
mkdir -p "$T"
pass=0; fail=0

for src in tests/cases/*.rb; do
  name=$(basename "$src" .rb)
  if ! "$CARM" build "$src" -o "$T/$name" 2>"$T/$name.err"; then
    echo "FAIL $name: build"; cat "$T/$name.err"; fail=$((fail+1)); continue
  fi
  "$T/$name" > "$T/$name.out"
  status=$?
  if [ $status -ne 0 ]; then echo "FAIL $name: exit status $status"; fail=$((fail+1)); continue; fi
  if cmp -s "$T/$name.out" "tests/cases/$name.expected"; then pass=$((pass+1)); else echo "FAIL $name: output differs"; diff "tests/cases/$name.expected" "$T/$name.out" | head; fail=$((fail+1)); fi
done

# programs that use the runtime library (need a linker other than `builtin`); also run with a stressed GC
if [ "${CARM_LINKER:-}" != "builtin" ]; then
  for src in tests/rt/*.rb; do
    name=$(basename "$src" .rb)
    if ! "$CARM" build "$src" -o "$T/$name" 2>"$T/$name.err"; then echo "FAIL rt/$name: build"; cat "$T/$name.err"; fail=$((fail+1)); continue; fi
    for stress in 0 1; do
      CARM_GC_STRESS=$stress "$T/$name" > "$T/$name.out" 2>"$T/$name.rt"
      if cmp -s "$T/$name.out" "tests/rt/$name.expected"; then pass=$((pass+1)); else echo "FAIL rt/$name (gc stress=$stress)"; diff "tests/rt/$name.expected" "$T/$name.out" | head -5; head -3 "$T/$name.rt"; fail=$((fail+1)); fi
    done
  done
fi

for src in tests/errors/*.rb; do
  name=$(basename "$src" .rb)
  if "$CARM" build "$src" -o "$T/$name" 2>"$T/$name.err"; then
    echo "FAIL $name: expected a compile error"; fail=$((fail+1)); continue
  fi
  if [ -s "$T/$name.err" ] && grep -q "$name.rb:[0-9]*:" "$T/$name.err"; then pass=$((pass+1)); else echo "FAIL $name: missing located diagnostic"; cat "$T/$name.err"; fail=$((fail+1)); fi
done

for src in tests/runtime/*.rb; do
  name=$(basename "$src" .rb)
  # programs that raise need the runtime library
  if [ "${CARM_LINKER:-}" = "builtin" ] && grep -q raise "$src"; then continue; fi
  if ! "$CARM" build "$src" -o "$T/$name" 2>"$T/$name.err"; then echo "FAIL $name: build"; cat "$T/$name.err"; fail=$((fail+1)); continue; fi
  "$T/$name" > "$T/$name.out" 2> "$T/$name.rt"
  status=$?
  if [ $status -eq 1 ] && cmp -s "$T/$name.out" "tests/runtime/$name.expected" && grep -q "$(cat tests/runtime/$name.stderr)" "$T/$name.rt"; then pass=$((pass+1)); else echo "FAIL $name: status=$status"; cat "$T/$name.rt"; fail=$((fail+1)); fi
done

# `carm run` and `carm ir`
out=$("$CARM" run tests/cases/hello.rb) && [ "$out" = "Hello, World!" ] && pass=$((pass+1)) || { echo "FAIL run"; fail=$((fail+1)); }
"$CARM" ir tests/cases/hello.rb | grep -q "func @main" && pass=$((pass+1)) || { echo "FAIL ir"; fail=$((fail+1)); }

# linker selection
"$CARM" linkers | grep -q "^builtin" && pass=$((pass+1)) || { echo "FAIL linkers"; fail=$((fail+1)); }
"$CARM" build --linker nope tests/cases/hello.rb -o "$T/x" 2>/dev/null; [ $? -eq 2 ] && pass=$((pass+1)) || { echo "FAIL unknown linker"; fail=$((fail+1)); }

rm -rf "$T"
echo "carm tests: $pass passed, $fail failed"
[ $fail -eq 0 ]
