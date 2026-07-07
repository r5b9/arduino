#!/usr/bin/env bash
set -euo pipefail

FQBN="${FQBN:-esp32:esp32:lolin_s3}"
SKETCH="${SKETCH:-display-test}"
PORT="${PORT:-/dev/ttyUSB0}"
MAX_WAIT_SEC="${MAX_WAIT_SEC:-45}"
MAX_RETRIES="${MAX_RETRIES:-8}"

log() {
  printf '[upload-safe] %s\n' "$*"
}

port_accessible() {
  [[ -e "$PORT" ]] || return 1
  [[ -r "$PORT" && -w "$PORT" ]] || return 1
  return 0
}

wait_for_port() {
  local waited=0
  while (( waited < MAX_WAIT_SEC )); do
    if port_accessible; then
      log "port ready: $PORT"
      ls -l "$PORT" || true
      return 0
    fi
    sleep 1
    (( waited += 1 ))
  done
  return 1
}

main() {
  log "target sketch=$SKETCH fqbn=$FQBN port=$PORT"

  if ! arduino-cli compile --fqbn "$FQBN" "$SKETCH"; then
    log "compile failed"
    exit 1
  fi

  local attempt=1
  while (( attempt <= MAX_RETRIES )); do
    log "attempt $attempt/$MAX_RETRIES"

    if ! wait_for_port; then
      log "port not ready after ${MAX_WAIT_SEC}s"
      attempt=$((attempt + 1))
      continue
    fi

    if arduino-cli upload -p "$PORT" --fqbn "$FQBN" "$SKETCH"; then
      log "upload succeeded"
      exit 0
    fi

    log "upload failed, retrying after 1s"
    sleep 1
    attempt=$((attempt + 1))
  done

  log "all retries exhausted"
  log "tip: unplug/replug board, then rerun"
  exit 2
}

main "$@"
