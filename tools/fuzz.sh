#!/bin/sh
# Fuzzes the two parsers for a fixed time each. Run inside the dev container,
# after "cmake --preset fuzz && cmake --build --preset fuzz".
# usage: tools/fuzz.sh [seconds per target] [seed]
# The seed fixes the mutation sequence; how far it gets depends on the machine.
set -eu
seconds=${1:-30}
seed=${2:-1}
build=build/fuzz
rm -rf "$build/corpus"
mkdir -p "$build/corpus/file" "$build/corpus/text"

# Real files as starting points: with and without landmarks.
cp examples/tiny_city.txt "$build/corpus/text/"
"$build/router_cli" import --text examples/tiny_city.txt --out "$build/corpus/file/plain" >/dev/null
"$build/router_cli" generate --width 4 --height 4 --out "$build/corpus/file/grid" >/dev/null
"$build/router_cli" landmarks --graph "$build/corpus/file/grid" --count 2 >/dev/null

for target in file text; do
    name=fuzz_graph_file
    [ "$target" = text ] && name=fuzz_text_graph
    if ! "$build/$name" -seed="$seed" -max_total_time="$seconds" -max_len=4096 -rss_limit_mb=2048 \
        -artifact_prefix="$build/" "$build/corpus/$target" >"$build/$name.log" 2>&1; then
        tail -40 "$build/$name.log"
        echo "FUZZ FAILURE in $name; the input is saved under $build/"
        exit 1
    fi
    echo "$name, seed $seed: $(grep -E '^Done ' "$build/$name.log")"
done
