#!/bin/zsh
# Alternating BM_Replay runs: rounds x layouts, rotating the order each round
cd "$(dirname "$0")"
mkdir -p results/replay
orders=("flat split split_side" "split split_side flat" "split_side flat split")
for round in 1 2 3 4 5 6; do
  for L in ${=orders[$(( (round - 1) % 3 + 1 ))]}; do
    build/$L/lob_bench --benchmark_filter='BM_Replay$' --benchmark_repetitions=5 \
      --benchmark_format=json --benchmark_out=results/replay/$L-r$round.json \
      --benchmark_out_format=json > /dev/null 2>&1
    echo "round $round $L done"
  done
done
