#!/usr/bin/env bash
# Compile the core with Quartus 17.0 Lite running in an amd64 Apple container
# (Rosetta).  Adapted from MemTest2_MiSTer / NigelBreslaw/apple-containers-example.
#
# Usage: scripts/quartus-build.sh [apple|docker] [project] [revision]
#
# Quartus is installed by scripts/quartus-setup.sh into $QUARTUS_CACHE_DIR
# (default build/quartus). An install made for another core can be shared by
# pointing QUARTUS_CACHE_DIR at its build/quartus directory.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="${1:-apple}"
PROJECT="${2:-Arcade-IremM90}"
REVISION="${3:-$PROJECT}"
INSTALL_ROOT="${QUARTUS_CACHE_DIR:-$ROOT/build/quartus}/intelFPGA_lite"
CPUS="${QUARTUS_CPUS:-4}"
MEMORY="${QUARTUS_MEMORY:-12g}"

[[ -x "$INSTALL_ROOT/17.0/quartus/bin/quartus_sh" ]] || {
  echo "Quartus is not installed in $INSTALL_ROOT; run 'QUARTUS_ACCEPT_EULA=1 make quartus-setup' first" >&2
  exit 1
}

case "$MODE" in
  apple)
    command -v container >/dev/null 2>&1 || { echo "Apple container is required" >&2; exit 1; }
    RUN=(
      container run --arch amd64 --rm --cpus "$CPUS" --memory "$MEMORY"
      --mount "type=bind,source=$INSTALL_ROOT,target=/opt/intelFPGA_lite,readonly"
      --mount "type=bind,source=$ROOT,target=/work"
      --workdir /work docker.io/library/quartus17-runtime:apple-amd64
    )
    ;;
  docker)
    command -v docker >/dev/null 2>&1 || { echo "Docker is required" >&2; exit 1; }
    RUN=(
      docker run --platform linux/amd64 --rm --cpus "$CPUS" --memory "$MEMORY"
      --volume "$INSTALL_ROOT:/opt/intelFPGA_lite:ro"
      --volume "$ROOT:/work"
      --workdir /work quartus17-runtime:docker-amd64
    )
    ;;
  *)
    echo "usage: scripts/quartus-build.sh [apple|docker] [project] [revision]" >&2
    exit 2
    ;;
esac

version="$("${RUN[@]}" quartus_sh --version)"
printf '%s\n' "$version" | grep -q 'Version 17\.0' || {
  echo "runtime is not Quartus 17.0:" >&2
  printf '%s\n' "$version" >&2
  exit 1
}

# NUM_PARALLEL_PROCESSORS ALL hangs quartus_map under Rosetta (its helper processes die and
# it waits on them forever), so the revision's qsf is limited to QUARTUS_PARALLEL for the
# compile and restored afterwards.
QSF="$ROOT/$REVISION.qsf"
QSF_SAVED="$(mktemp)"
cp "$QSF" "$QSF_SAVED"
trap 'cp "$QSF_SAVED" "$QSF"; rm -f "$QSF_SAVED"' EXIT
sed -i '' -E "s/^(set_global_assignment -name NUM_PARALLEL_PROCESSORS ).*/\1${QUARTUS_PARALLEL:-4}/" "$QSF"

"${RUN[@]}" quartus_sh --flow compile "$PROJECT" -c "$REVISION"

RBF="$ROOT/output_files/$REVISION.rbf"
[[ -f "$RBF" ]] || { echo "Quartus completed without output_files/$REVISION.rbf" >&2; exit 1; }

if grep -q "Timing requirements not met" "$ROOT/output_files/$REVISION.sta.rpt" 2>/dev/null; then
  echo "WARNING: timing requirements not met, see output_files/$REVISION.sta.rpt" >&2
fi

echo "$RBF"
