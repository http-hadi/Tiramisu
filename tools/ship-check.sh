#!/usr/bin/env bash
# tools/ship-check.sh <gate-log> <gated-commit>
# Mechanical pre-push check for the repair agent (and anyone shipping).
# Exits 0 only when the gate log proves the exact tree being pushed passed
# the full gate: the log must contain GATE_RC=0, and HEAD must equal the
# gated commit, or differ from it by the manifest bump only.
set -u
log="$1"
gated="$2"
grep -q "GATE_RC=0" "$log" || { echo "ship-check: gate log has no GATE_RC=0"; exit 1; }
head="$(git rev-parse HEAD)"
if [ "$head" = "$gated" ]; then
  echo "ship-check: HEAD $head == gated tree, gate green"
  exit 0
fi
diff_files="$(git diff --name-only "$gated"..HEAD)"
if [ "$diff_files" = "package/AppxManifest.xml" ]; then
  echo "ship-check: HEAD differs from gated tree by manifest bump only, gate green"
  exit 0
fi
echo "ship-check: HEAD $head differs from gated tree $gated by: $diff_files"
echo "ship-check: re-gate before pushing"
exit 1
