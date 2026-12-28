#!/bin/bash
# variants/meshbbs/take-in.sh <commit of MeshCore>
#
# Merges it, except for MeshCore's automatic builds in .github/workflows. They
# are made for MeshCore's releases, and here they would run with our rights.
set -euo pipefail
cd "$(dirname "$0")/../.."
ours=$(git rev-parse HEAD)
git merge -q --no-commit --no-ff "$1" || git rev-parse -q --verify MERGE_HEAD > /dev/null
git checkout -q "$ours" -- .github/workflows
git diff --cached --name-only --no-renames --diff-filter=A "$ours" -- .github/workflows | while read -r new; do git rm -qf -- "$new"; done
if [ -n "$(git ls-files --unmerged)" ]; then
  echo "These no longer fit together:"
  git diff --name-only --diff-filter=U
  exit 1
fi
git commit -q -m "Merge the newest MeshCore"
