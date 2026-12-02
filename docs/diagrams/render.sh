#!/usr/bin/env bash
# Regenerate every diagram SVG from its source in src/.
# Needs Graphviz (dot) and python3.   Run:  docs/diagrams/render.sh
set -e
cd "$(dirname "$0")"
for f in src/*.dot; do
  name=$(basename "$f" .dot)
  dot -Tsvg "$f" -o "$name.svg"
  echo "wrote $name.svg"
done
python3 src/sequences.py
