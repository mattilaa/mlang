#!/usr/bin/env bash
# Publish the documentation to the live GitHub wiki.
#
#   scripts/publish_wiki.sh --dry-run    # show what would change
#   scripts/publish_wiki.sh              # commit and push to the wiki
#
# Options:
#   --wiki-url URL  Wiki repository (default: git@github.com:mattilaa/mlang.wiki.git)
#   --dry-run       Show the changes without committing or pushing
set -euo pipefail

repo_root="$(cd "$(dirname "$0")/.." && pwd)"
wiki_url="git@github.com:mattilaa/mlang.wiki.git"
dry_run=false
while [[ $# -gt 0 ]]; do
  case "$1" in
    --wiki-url) [[ $# -ge 2 ]] || { echo "error: --wiki-url requires a value" >&2; exit 2; }; wiki_url="$2"; shift 2 ;;
    --dry-run) dry_run=true; shift ;;
    -h|--help) sed -n '2,/^set -euo/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
    *) echo "error: unknown option: $1" >&2; exit 2 ;;
  esac
done

cd "$repo_root"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

# The live wiki must match the pages reviewed and committed in docs/wiki.
python3 scripts/generate_github_wiki.py --output "$work/generated" >/dev/null
if ! diff -r docs/wiki "$work/generated" >/dev/null; then
  echo "error: docs/wiki is out of date; run scripts/generate_github_wiki.py and commit the result" >&2
  exit 1
fi

git clone --quiet "$wiki_url" "$work/wiki"
python3 scripts/generate_github_wiki.py --output "$work/wiki" >/dev/null
git -C "$work/wiki" add -A
if git -C "$work/wiki" diff --cached --quiet; then
  echo "The GitHub wiki is already up to date."
  exit 0
fi
git -C "$work/wiki" diff --cached --stat
if $dry_run; then
  echo "Dry run: nothing was published."
  exit 0
fi
git -C "$work/wiki" commit --quiet -m "Update wiki for MLang $(tr -d '[:space:]' < version.txt)

- Generated from mattilaa/mlang@$(git rev-parse --short HEAD)."
git -C "$work/wiki" push --quiet origin HEAD
echo "Published the GitHub wiki."
