#!/usr/bin/env bash
# Refresh the canonical second brain (../second-brain): code graph + Obsidian export.
# No LLM calls. Run by .git/hooks/post-commit and post-merge, or by hand.
set -u

repo="$(git rev-parse --show-toplevel)" || exit 1
out="../second-brain/graphify-out"
cd "$repo" || exit 1

# Only the main checkout may write the graph; worktrees would change its scan root.
if [ "$(basename "$repo")" != "alien-simon-says" ] || [ ! -f "$out/graph.json" ]; then
  echo "second-brain: not the main checkout, skipped"
  exit 0
fi

graphify="$(command -v graphify || echo "$HOME/.local/bin/graphify")"

if ! GRAPHIFY_OUT="$out" "$graphify" update .; then
  echo "second-brain: graph update FAILED (after deleting code, rerun with GRAPHIFY_FORCE=1)" >&2
  exit 1
fi

if ! "$graphify" export obsidian --graph "$out/graph.json" \
    --labels "$out/.graphify_labels.json" --dir "$out/obsidian"; then
  echo "second-brain: Obsidian export FAILED" >&2
  exit 1
fi
