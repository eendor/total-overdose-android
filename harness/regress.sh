#!/bin/bash
# Fixed regression, about a minute, inside WSL: harness/regress.sh [functions] [seed]
# MMX ops against the CPU, lifted functions against Unicorn, one boot smoke test. No gameplay.
H="$(cd "$(dirname "$0")" && pwd)"; T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT; cd "$T"; bad=0
clang-18 -O1 -mmmx "-I$H/../recomp/runtime" "$H/mmxtest.c" -o mmxtest && ./mmxtest > mmx.log & p1=$!
timeout 110 "$HOME/.cache/tod-venv/bin/python" -I "$H/difftest.py" --count "${1:-1000}" --seed "${2:-1}" --jobs 3 > diff.log 2>&1 & p2=$!
timeout 40 bash "$H/run.sh" "$H/smoke.txt" > boot.log 2>&1 & p3=$!
check() { if "${@:2}"; then echo "PASS $1"; else echo "FAIL $1"; bad=1; fi; }
clang-18 "-I$H/../recomp/runtime" "$H/pacertest.c" -o pacertest; check frame-pacer ./pacertest
wait $p1; check mmx [ $? = 0 ]
wait $p2; check difftest [ $? = 0 ]; tail -n 1 diff.log
grep -q ' failed 0 ' diff.log || { check difftest-result false; tail -n 12 diff.log; }
wait $p3; check boot [ $? = 0 ]
check no-unresolved bash -c '! grep -E "unresolved guest|not lifted|STOPPED|SIGSEGV|[1-9][0-9]* left unresolved" boot.log'
check video-and-audio grep -E '^state scene=video frame=[1-9][0-9]* audio=[1-9][0-9]* loud=[1-9]' boot.log
check fills-screen grep -q -- '-> 0,0–1920,1080 (1920x1080 surface)' boot.log
grep 'Perf:' boot.log
exit $bad
