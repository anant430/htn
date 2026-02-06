#!/usr/bin/env bash
# ThreadSanitizer over the full suite, including the end-to-end server test.
set -euo pipefail

./scripts/build.sh Tsan

# TSan's shadow memory needs more ASLR entropy than modern kernels leave it,
# so the mapping fails outright ("unexpected memory mapping"). setarch -R
# disables randomisation for the child process only -- no sudo, no sysctl.
RUN=""
if command -v setarch >/dev/null; then RUN="setarch $(uname -m) -R"; fi

status=0
for t in build-tsan/tests/test_*; do
    [ -x "$t" ] || continue
    name=$(basename "$t")
    if $RUN "$t" --no-fork >/dev/null 2>/tmp/tsan-$name.log; then
        echo "OK   $name"
    else
        echo "RACE $name"; cat /tmp/tsan-$name.log; status=1
    fi
done

[ $status -eq 0 ] && echo "OK: ThreadSanitizer clean"
exit $status
