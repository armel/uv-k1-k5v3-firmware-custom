#!/usr/bin/env bash
set -euo pipefail

# ---------------------------------------------
# Usage:
#   ./compile-firmware.sh [Preset] [CMake options...]
# Examples:
#   ./compile-firmware.sh Fusion
#   ./compile-firmware.sh Transfer
#   ./compile-firmware.sh FieldOps
#   ./compile-firmware.sh Labs
#   ./compile-firmware.sh Fusion -DDEV=ON
#   ./compile-firmware.sh FieldOps -DENABLE_VOX=OFF
#   ./compile-firmware.sh All
#   ./compile-firmware.sh all
# Default preset: "Fusion"
# ---------------------------------------------

IMAGE=uvk1-uvk5v3
RELEASE_PRESETS=(Fusion Service K10)
FLASH_LIMIT=$((118 * 1024))
RAM_LIMIT=$((16 * 1024))
ASSETS_LIMIT=$((16 * 1024))   # firmware asset zone of a slot (MB_ASSET_SLOT_SIZE)

PRESET=${1:-Fusion}
shift || true  # remove preset from arguments if present

# Match compile-app.sh: accept either capitalization for the aggregate target.
if [[ "$PRESET" == [Aa][Ll][Ll] ]]; then
  PRESET=All
fi

# Any remaining args will be treated as CMake cache variables
EXTRA_ARGS=("$@")

# ---------------------------------------------
# Validate preset name
# ---------------------------------------------
if [[ ! "$PRESET" =~ ^(Custom|Fusion|Service|K10|All)$ ]]; then
  echo "❌ Unknown preset: '$PRESET'"
  echo "Valid presets are: Custom, Fusion, Service, K10, All"
  exit 1
fi

QUIET=0
if [[ "$PRESET" == "All" ]]; then
  QUIET=1
fi

# Remember whether the script itself was started from an interactive terminal.
# The build output is piped through tee below, so checking stdout later from
# run_preset_build() would always report a non-terminal.
INTERACTIVE=0
TTY_ROWS=0
TTY_COLS=0
if [[ -t 1 ]]; then
  INTERACTIVE=1
  # Capture the real terminal size now, while the terminal is reachable. Piping
  # the build through tee stops Docker from propagating the size to the
  # container PTY (it ends up 0x0), and with an unknown width Ninja cannot elide
  # its [current/total] progress line: it overflows, wraps and scrolls instead
  # of updating in place. We forward this size and re-apply it with stty inside
  # the container (see run_preset_build). Read from /dev/tty so a redirected
  # stdin/stdout does not hide it.
  if _sz=$(stty size </dev/tty 2>/dev/null) && [[ "$_sz" =~ ^[0-9]+[[:space:]]+[0-9]+$ ]]; then
    TTY_ROWS=${_sz%%[[:space:]]*}
    TTY_COLS=${_sz##*[[:space:]]}
  fi
fi

# ---------------------------------------------
# Build the Docker image (only needed once)
# ---------------------------------------------
if [[ "$(docker images -q "$IMAGE")" == "" ]]; then
  echo "🐳 Building Docker image..."
  docker build -q -t "$IMAGE" . >/dev/null
fi
export MSYS_NO_PATHCONV=1

RESULT_PRESETS=()
RESULT_FLASH_SIZES=()
RESULT_RAM_SIZES=()
RESULT_ASSET_SIZES=()

run_preset_build() {
  local preset="$1"
  local docker_tty_arg=""
  local docker_term_env=()
  local docker_user_arg=()
  local stty_prefix=""

  # Give Ninja a pseudo-terminal for an interactive single-preset build. This
  # lets it refresh its [current/total] progress on one line. Batch/redirected
  # builds keep plain line-oriented output suitable for logs and CI.
  if (( INTERACTIVE && ! QUIET )); then
    docker_tty_arg="-t"
    # Ninja only draws its single-line [current/total] progress when TERM is
    # set and not "dumb". `docker run -t` allocates a PTY but does not reliably
    # export TERM when stdout is piped (here, into tee), so Ninja falls back to
    # printing every progress line (the scrolling behaviour). Force a sane value.
    docker_term_env=(-e "TERM=${TERM:-xterm-256color}")
    # Piping the build through tee leaves the container PTY sized 0x0, so Ninja
    # cannot elide its progress line and it wraps/scrolls. Re-apply the real
    # terminal size (captured at start-up) with stty before building, so Ninja
    # elides to the actual width and updates a single line in place.
    if (( TTY_COLS > 0 && TTY_ROWS > 0 )); then
      stty_prefix="stty rows ${TTY_ROWS} cols ${TTY_COLS} 2>/dev/null || true; "
    fi
  fi

  # --user is only needed on native Linux Docker, where it keeps build
  # artefacts owned by the host user instead of root. Docker Desktop (macOS,
  # Windows) already remaps bind-mount ownership to the host user, so --user is
  # redundant there -- and worse, combined with an allocated TTY (-t) it stops
  # the container process from seeing a pseudo-terminal, forcing Ninja back into
  # scrolling line output. So drop it everywhere except native Linux.
  case "$(uname -s)" in
    Linux) docker_user_arg=(-u "$(id -u):$(id -g)") ;;
  esac

  # The ${var:+...} and ${array[@]+...} forms avoid expanding an empty array,
  # which Bash 3.2 treats as an unbound variable when nounset is enabled.
  docker run --rm ${docker_tty_arg:+"$docker_tty_arg"} \
    ${docker_term_env[@]+"${docker_term_env[@]}"} \
    ${docker_user_arg[@]+"${docker_user_arg[@]}"} \
    -v "$PWD":/src -w /src "$IMAGE" \
    bash -c "${stty_prefix}"'which arm-none-eabi-gcc && arm-none-eabi-gcc --version &&
             cmake --fresh --preset "$1" "${@:2}" &&
             cmake --build --preset "$1" -j' \
    bash "$preset" ${EXTRA_ARGS[@]+"${EXTRA_ARGS[@]}"}
}

build_preset() {
  local preset="$1"
  local preset_slug log_file bin_file flash_size ram_size status warning_count

  # macOS ships Bash 3.2, which does not support Bash 4's ${var,,} syntax.
  preset_slug="$(printf '%s' "$preset" | tr '[:upper:]' '[:lower:]')"
  log_file="$(mktemp)"
  bin_file=""

  find "build/${preset}" -maxdepth 1 -type f -name 'f4hwn.*' -delete 2>/dev/null || true

  if (( QUIET )); then
    printf "🔨 Building %-10s ... " "$preset"
    if run_preset_build "$preset" >"$log_file" 2>&1; then
      status=0
    else
      status=$?
    fi
  else
    echo ""
    echo "=== 🚀 Building preset: ${preset} ==="
    echo "---------------------------------------------"
    if (( INTERACTIVE )); then
      # Do not put a line-oriented filter after tee here: it would buffer
      # Ninja's carriage-return progress updates and defeat the TTY display.
      if run_preset_build "$preset" 2>&1 | tee "$log_file"; then
        status=0
      else
        status=$?
      fi
    else
      if run_preset_build "$preset" 2>&1 | tee "$log_file" | awk '
        /^Memory region[[:space:]]+Used Size[[:space:]]+Region Size/ { next }
        /^[[:space:]]+RAM:[[:space:]]/ { next }
        /^[[:space:]]+FLASH:[[:space:]]/ { next }
        /^[[:space:]]+FW_ASSETS:[[:space:]]/ { next }
        { print; fflush() }
      '; then
        status=0
      else
        status=$?
      fi
    fi
  fi

  if (( status != 0 )); then
    if (( QUIET )); then
      printf "❌ FAILED\n\n"
      cat "$log_file"
    else
      echo "❌ Failed: ${preset}"
    fi
    rm -f -- "$log_file"
    return "$status"
  fi

  bin_file="build/${preset}/f4hwn.${preset_slug}.bin"
  if [[ -z "$bin_file" || ! -f "$bin_file" ]]; then
    if (( QUIET )); then
      printf "❌ FAILED\n"
    fi
    echo "❌ Expected binary not found: $bin_file"
    if (( QUIET )); then
      cat "$log_file"
    fi
    rm -f -- "$log_file"
    return 1
  fi

  # With firmware assets, the .bin is the release package (image + asset
  # pack): the internal flash only holds the image.
  if [[ -f "build/${preset}/f4hwn.${preset_slug}.image.bin" ]]; then
    flash_size="$(wc -c < "build/${preset}/f4hwn.${preset_slug}.image.bin")"
  else
    flash_size="$(wc -c < "$bin_file")"
  fi
  ram_size="$(awk '$1 == "RAM:" {
    value = $2
    if ($3 == "KB") value *= 1024
    else if ($3 == "MB") value *= 1024 * 1024
    printf "%.0f\n", value
  }' "$log_file" | tail -n 1)"

  if [[ ! "$ram_size" =~ ^[0-9]+$ ]]; then
    if (( QUIET )); then
      printf "❌ FAILED\n"
    fi
    echo "❌ Could not read RAM usage from linker output"
    if (( QUIET )); then
      cat "$log_file"
    fi
    rm -f -- "$log_file"
    return 1
  fi

  RESULT_PRESETS+=("$preset")
  RESULT_FLASH_SIZES+=("$flash_size")
  RESULT_RAM_SIZES+=("$ram_size")
  # Asset pack (32-byte header + payload), empty when the preset has none.
  if [[ -f "build/${preset}/f4hwn.${preset_slug}.assets.bin" ]]; then
    RESULT_ASSET_SIZES+=("$(wc -c < "build/${preset}/f4hwn.${preset_slug}.assets.bin" | tr -d ' ')")
  else
    RESULT_ASSET_SIZES+=("")
  fi

  if (( QUIET )); then
    warning_count="$(grep -c 'warning:' "$log_file" || true)"
    if (( warning_count > 0 )); then
      printf "⚠️  OK (%d warning%s)\n" "$warning_count" "$([[ "$warning_count" -eq 1 ]] || printf 's')"
    else
      printf "✅ OK\n"
    fi
  else
    echo "✅ Done: ${preset}"
  fi
  rm -f -- "$log_file"
}

print_summary() {
  local i
  local flash_used flash_free flash_bp flash_pct
  local flash_used_kib100 flash_free_kib100 flash_used_kib flash_free_kib
  local ram_used ram_free ram_bp ram_pct
  local ram_used_kib100 ram_free_kib100 ram_used_kib ram_free_kib

  echo ""
  printf "💾 Flash (limit: %d B / %d.00 KiB)\n" "$FLASH_LIMIT" "$((FLASH_LIMIT / 1024))"
  printf "%-10s | %10s | %10s | %10s | %10s | %7s\n" \
    "Preset" "Used (B)" "Used (KiB)" "Free (B)" "Free (KiB)" "Usage"
  printf "%-10s-+-%10s-+-%10s-+-%10s-+-%10s-+-%7s\n" \
    "----------" "----------" "----------" "----------" "----------" "-------"

  for i in "${!RESULT_PRESETS[@]}"; do
    flash_used="${RESULT_FLASH_SIZES[$i]}"
    flash_free=$((FLASH_LIMIT - flash_used))
    flash_bp=$(((flash_used * 10000 + FLASH_LIMIT / 2) / FLASH_LIMIT))
    flash_used_kib100=$(((flash_used * 100 + 512) / 1024))
    flash_free_kib100=$(((flash_free * 100 + 512) / 1024))
    printf -v flash_pct "%d.%02d%%" "$((flash_bp / 100))" "$((flash_bp % 100))"
    printf -v flash_used_kib "%d.%02d" "$((flash_used_kib100 / 100))" "$((flash_used_kib100 % 100))"
    printf -v flash_free_kib "%d.%02d" "$((flash_free_kib100 / 100))" "$((flash_free_kib100 % 100))"

    printf "%-10s | %10d | %10s | %10d | %10s | %7s\n" \
      "${RESULT_PRESETS[$i]}" "$flash_used" "$flash_used_kib" \
      "$flash_free" "$flash_free_kib" "$flash_pct"
  done

  echo ""
  printf "🧠 RAM (limit: %d B / %d.00 KiB)\n" "$RAM_LIMIT" "$((RAM_LIMIT / 1024))"
  printf "%-10s | %10s | %10s | %10s | %10s | %7s\n" \
    "Preset" "Used (B)" "Used (KiB)" "Free (B)" "Free (KiB)" "Usage"
  printf "%-10s-+-%10s-+-%10s-+-%10s-+-%10s-+-%7s\n" \
    "----------" "----------" "----------" "----------" "----------" "-------"

  for i in "${!RESULT_PRESETS[@]}"; do
    ram_used="${RESULT_RAM_SIZES[$i]}"
    ram_free=$((RAM_LIMIT - ram_used))
    ram_bp=$(((ram_used * 10000 + RAM_LIMIT / 2) / RAM_LIMIT))
    ram_used_kib100=$(((ram_used * 100 + 512) / 1024))
    ram_free_kib100=$(((ram_free * 100 + 512) / 1024))
    printf -v ram_pct "%d.%02d%%" "$((ram_bp / 100))" "$((ram_bp % 100))"
    printf -v ram_used_kib "%d.%02d" "$((ram_used_kib100 / 100))" "$((ram_used_kib100 % 100))"
    printf -v ram_free_kib "%d.%02d" "$((ram_free_kib100 / 100))" "$((ram_free_kib100 % 100))"

    printf "%-10s | %10d | %10s | %10d | %10s | %7s\n" \
      "${RESULT_PRESETS[$i]}" "$ram_used" "$ram_used_kib" \
      "$ram_free" "$ram_free_kib" "$ram_pct"
  done

  local assets_used assets_free assets_bp assets_pct
  local assets_used_kib100 assets_free_kib100 assets_used_kib assets_free_kib
  local has_assets=0

  for i in "${!RESULT_PRESETS[@]}"; do
    if [[ -n "${RESULT_ASSET_SIZES[$i]}" ]]; then
      has_assets=1
    fi
  done

  if (( has_assets )); then
    echo ""
    printf "🗄️ Firmware assets (limit: %d B / %d.00 KiB per slot)\n" "$ASSETS_LIMIT" "$((ASSETS_LIMIT / 1024))"
    printf "%-10s | %10s | %10s | %10s | %10s | %7s\n" \
      "Preset" "Used (B)" "Used (KiB)" "Free (B)" "Free (KiB)" "Usage"
    printf "%-10s-+-%10s-+-%10s-+-%10s-+-%10s-+-%7s\n" \
      "----------" "----------" "----------" "----------" "----------" "-------"

    for i in "${!RESULT_PRESETS[@]}"; do
      assets_used="${RESULT_ASSET_SIZES[$i]}"
      if [[ -z "$assets_used" ]]; then
        printf "%-10s | %10s | %10s | %10s | %10s | %7s\n" \
          "${RESULT_PRESETS[$i]}" "-" "-" "-" "-" "-"
        continue
      fi
      assets_free=$((ASSETS_LIMIT - assets_used))
      assets_bp=$(((assets_used * 10000 + ASSETS_LIMIT / 2) / ASSETS_LIMIT))
      assets_used_kib100=$(((assets_used * 100 + 512) / 1024))
      assets_free_kib100=$(((assets_free * 100 + 512) / 1024))
      printf -v assets_pct "%d.%02d%%" "$((assets_bp / 100))" "$((assets_bp % 100))"
      printf -v assets_used_kib "%d.%02d" "$((assets_used_kib100 / 100))" "$((assets_used_kib100 % 100))"
      printf -v assets_free_kib "%d.%02d" "$((assets_free_kib100 / 100))" "$((assets_free_kib100 % 100))"

      printf "%-10s | %10d | %10s | %10d | %10s | %7s\n" \
        "${RESULT_PRESETS[$i]}" "$assets_used" "$assets_used_kib" \
        "$assets_free" "$assets_free_kib" "$assets_pct"
    done
  fi

  echo ""
  if (( ${#RESULT_PRESETS[@]} == 1 )); then
    echo "🎉 Preset ${RESULT_PRESETS[0]} built successfully!"
  else
    echo "🎉 All presets built successfully!"
  fi
}

# ---------------------------------------------
# Handle 'All' preset
# ---------------------------------------------
if [[ "$PRESET" == "All" ]]; then
  for p in "${RELEASE_PRESETS[@]}"; do
    build_preset "$p"
  done
else
  build_preset "$PRESET"
fi
print_summary
