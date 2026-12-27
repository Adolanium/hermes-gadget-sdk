#!/bin/sh
# Fuzzes every target at the same time: firmware/fuzz/run.sh <build directory> [seconds]
# Fails when one finds something; the inputs are in <build directory>/findings.
set -u
build=${1:?usage: run.sh <build directory> [seconds]}
seconds=${2:-60}
here=$(dirname "$0")
mkdir -p "$build/findings"

pids=
for target in json frames app; do
  mkdir -p "$build/corpus/$target"
  set -- -max_total_time="$seconds" -timeout=20 -rss_limit_mb=2048 -print_funcs=0 -print_final_stats=1 \
    -artifact_prefix="$build/findings/$target-"
  if [ "$target" = app ]; then set -- "$@" -max_len=8192 -dict="$here/app.dict"; else set -- "$@" -max_len=4096; fi
  "$build/hg_fuzz_$target" "$@" "$build/corpus/$target" "$here/seeds/$target" >"$build/$target.log" 2>&1 &
  pids="$pids $target:$!"
done

failed=0
for entry in $pids; do
  target=${entry%%:*}
  if wait "${entry#*:}"; then
    echo "$target: nothing found in $(sed -n 's/^stat::number_of_executed_units: *//p' "$build/$target.log") runs"
  else
    failed=1
    echo "$target: FAILED"
    grep -v '^#' "$build/$target.log" | tail -60
  fi
done
exit $failed
