#!/usr/bin/env bash
R=/mnt/c/Users/krish/htn
overall=0
export OUT=/tmp/htnb-dbg
bash "$R/.gccbuild.sh" debug 2>&1 | tail -3
[ -x "$OUT/htn" ] || { echo "BUILD FAILED"; exit 1; }
cd "$OUT" || exit 1

echo "--- full scale ---"
for t in test_spsc test_logring test_server; do
  s=$( { /usr/bin/time -f "%es" ./$t --no-fork >/dev/null; } 2>&1 ) && echo "PASS $t ($s)" || { echo "FAIL $t"; overall=1; }
done

echo "--- HTN_TEST_ITERS=20000 (what Helgrind CI uses) ---"
export HTN_TEST_ITERS=20000
for t in test_spsc test_logring test_server; do
  s=$( { /usr/bin/time -f "%es" ./$t --no-fork >/dev/null; } 2>&1 ) && echo "PASS $t ($s)" || { echo "FAIL $t"; overall=1; }
done

echo "--- full suite, default scale ---"
unset HTN_TEST_ITERS
for t in test_*; do ./$t --no-fork >/dev/null 2>&1 && echo "PASS $t" || { echo "FAIL $t"; overall=1; }; done
echo "OVERALL=$overall"
exit $overall
