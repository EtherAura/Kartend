#!/usr/bin/env bash
# Runs inside the clean AppImage test container. Only the download is safe
# to repeat: never rerun an interrupted RPM transaction in the same root.
set -euo pipefail

(($#)) || { echo "No AppImage smoke test packages specified" >&2; exit 2; }
log=$(mktemp)
trap 'rm -f "$log"' EXIT

run_phase() {
  local phase=$1 limit=$2 start=$SECONDS status=0
  shift 2
  echo "AppImage: DNF $phase (limit ${limit}s)" >&2
  timeout --kill-after=10 "$limit" dnf "$@" >"$log" 2>&1 || status=$?
  echo "AppImage: DNF $phase finished after $((SECONDS - start))s (exit $status)" >&2
  if ((status != 0)); then
    tail -n 40 "$log" >&2
  fi
  return "$status"
}

# Leave room inside the old 600s ceiling for a second fetch, backoff,
# cache-only install and the kill grace periods. Drop slow transfers early
# so DNF can try another mirror before the wall-clock deadline.
install=(install -y --setopt=install_weak_deps=False "$@")
fetch=(--downloadonly --setopt=timeout=15 --setopt=minrate=32768 --setopt=retries=2)
status=0
run_phase "download 1/2" 200 "${install[@]}" "${fetch[@]}" || status=$?
if ((status != 0)); then
  # GNU timeout, or a transient libcurl DNS, connection or transfer error.
  # A bad package name, dependency conflict or signature error must stay red.
  if ((status != 124 && status != 137)) &&
    ! grep -Eq 'Curl error \((6|7|18|28|52|55|56)\)' "$log"; then
    exit "$status"
  fi
  echo "AppImage: retrying DNF download with refreshed mirror selection" >&2
  sleep 5
  run_phase "download 2/2" 200 --refresh --setopt=fastestmirror=True "${install[@]}" "${fetch[@]}"
fi
run_phase "cache-only install" 150 --cacheonly "${install[@]}"
