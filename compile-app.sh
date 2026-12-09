#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# Build overlay-app blobs (.app), the counterpart of compile-firmware.sh.
#
# Usage:
#   ./compile-app.sh                # build every non-test app
#   ./compile-app.sh All            # build every non-test app
#   ./compile-app.sh breakout       # build one app
#   ./compile-app.sh fm foxhunt     # build several apps
#
# Each app is compiled in the uvk1-uvk5v3 Docker image, linked at the pinned
# overlay VMA, packed into build/Apps/<Name>.app (named after the app's human
# label, spaces stripped), and reported against the 4 KiB overlay budget. Apps
# are auto-discovered from App/apps/<name>/build.sh.
# ---------------------------------------------------------------------------
set -euo pipefail

IMAGE=uvk1-uvk5v3
APPS_DIR=App/apps
OUT_DIR=build/Apps
OVERLAY_MAX=4096
PAGED_FLAG=0x1000                   # APP_FLAG_PAGED (App/apps/app_overlay.h)
BIG_SLOT_FLAG=0x2000                # APP_FLAG_BIG_SLOT: --big-slot, for a record log
PAGED_CODE_MAX=12288                # APP_BIG_CODE_MAX: code area of a big slot
SECTOR_SIZE=4096                    # APP_SECTOR_SIZE
LOG_SECTORS_MAX=2                   # rec_log: sectors past the code, at most
LEAF_DIR_SIZE=20                    # sizeof(app_leaf_dir_t) (App/apps/app_overlay.h, pack_app.py)
LEAF_ENTRY_SIZE=8                   # sizeof(app_leaf_t)
LEAF_MAX=16                         # APP_LEAF_MAX: leaves per paged app
ASSET_MAX=3840                      # APP_ASSET_MAX: assets per slot, in its header sector
APP_VMA=${APP_VMA:-0x20000280}      # pinned overlay VMA (Core/py32f071xb.ld)
ALL_EXCLUDED_APPS=(handoffa handoffb vfotest) # API test apps remain explicit targets

cd "$(dirname "$0")"

# Prevent Git Bash/MSYS from rewriting container paths as Windows paths.
export MSYS_NO_PATHCONV=1

# --- discover apps (any App/apps/<name>/build.sh) ---
ALL_APPS=()
for d in "$APPS_DIR"/*/; do
    [ -f "${d}build.sh" ] && ALL_APPS+=("$(basename "$d")")
done
if [ "${#ALL_APPS[@]}" -eq 0 ]; then
    echo "❌ No apps found under $APPS_DIR/*/build.sh"; exit 1
fi

# --- select targets ---
if [ "$#" -eq 0 ] || [[ "${1:-}" == [Aa][Ll][Ll] ]]; then
    TARGETS=()
    for app in "${ALL_APPS[@]}"; do
        excluded=0
        for test_app in "${ALL_EXCLUDED_APPS[@]}"; do
            [ "$app" = "$test_app" ] && excluded=1
        done
        [ "$excluded" -eq 0 ] && TARGETS+=("$app")
    done
else
    TARGETS=()
    for want in "$@"; do
        ok=0
        for a in "${ALL_APPS[@]}"; do [ "$a" = "$want" ] && ok=1; done
        if [ "$ok" -eq 0 ]; then
            echo "❌ Unknown app '$want'. Available: ${ALL_APPS[*]} (or All)"; exit 1
        fi
        TARGETS+=("$want")
    done
fi

command -v docker >/dev/null 2>&1 || { echo "❌ docker not found"; exit 1; }
if [[ "$(docker images -q "$IMAGE")" == "" ]]; then
    echo "🐳 Building Docker image..."; docker build -q -t "$IMAGE" . >/dev/null
fi
mkdir -p "$OUT_DIR"

# Give the container a pseudo-TTY when we are interactive, so build.sh's
# single-line [k/3] progress refreshes in place (same trick as the firmware
# build gives Ninja). Batch/redirected runs stay plain and line-oriented.
TTY_ARG=""; [[ -t 1 ]] && TTY_ARG="-t"

echo
echo "🚀 Building overlay apps"
printf '   VMA %s · budget %d B (%d.00 KiB overlay) · %d B paged (big slot) · out %s/\n\n' \
    "$APP_VMA" "$OVERLAY_MAX" "$((OVERLAY_MAX / 1024))" "$PAGED_CODE_MAX" "$OUT_DIR"

files=(); sizes=(); vmas=(); states=(); asset_sizes=(); budgets=()
paged_apps=(); paged_labels=()      # paged apps detailed after the table: built alone, or failed
fail=0

read_u32le() { od -An -tx1 -j"$2" -N4 "$1" | awk 'NF{printf "0x%s%s%s%s",$4,$3,$2,$1}'; }
read_u16le() { od -An -tx1 -j"$2" -N2 "$1" | awk 'NF{printf "0x%s%s",$2,$1}'; }

for app in "${TARGETS[@]}"; do
    # Existing Windows clones may still contain CRLF app scripts even after
    # .gitattributes is updated, so normalize the script before Bash reads it.
    if docker run --rm ${TTY_ARG:+"$TTY_ARG"} -u "$(id -u):$(id -g)" \
            -v "$PWD":/work -w "/work/$APPS_DIR/$app" \
            -e PATH="/opt/toolchain/bin:/usr/bin:/bin" -e APP_VMA="$APP_VMA" \
            "$IMAGE" bash -c "set -eo pipefail; rm -f -- \"\$1\"; sed 's/\r$//' ./build.sh | bash" \
            bash "$app.map"; then
        appfile=$(ls -1 "$APPS_DIR/$app"/*.app 2>/dev/null | head -1)
        if [ -n "$appfile" ] && [ -f "$appfile" ]; then
            cp -f "$appfile" "$OUT_DIR/"
            base=$(basename "$appfile")
            code=$(( $(read_u32le "$appfile" 8) ))       # app_header_t.code_size
            assets=$(( $(read_u16le "$appfile" 60) ))    # app_header_t.asset_size
            flags=$(( $(read_u16le "$appfile" 18) ))     # app_header_t.flags
            vma=$(read_u32le "$appfile" 52)
            # A paged app (APP_FLAG_PAGED) only loads its root into the overlay:
            # its code area is bounded by a big slot instead (pack_app.py checks it).
            budget=$OVERLAY_MAX; [ $(( flags & PAGED_FLAG )) -ne 0 ] && budget=$PAGED_CODE_MAX
            state="✅ OK"; [ "$code" -gt "$budget" ] && { state="🚨 OVERFLOW (+$((code - budget)) B)"; fail=1; }
            slot_note=""
            if [ "$budget" -ne "$OVERLAY_MAX" ]; then
                slot_note="big slot · paged"
                if [ "${#TARGETS[@]}" -eq 1 ]; then
                    paged_apps+=("$app"); paged_labels+=("$base")
                fi
            elif [ $(( flags & BIG_SLOT_FLAG )) -ne 0 ]; then
                # A big slot only adds flash: the code still runs in the overlay.
                slot_note="big slot"
            fi
            if [ $(( flags & BIG_SLOT_FLAG )) -ne 0 ]; then
                # The record log takes the sectors past the code, two at most
                # (app_rec_log, App/apps/app_overlay.c).
                log_sectors=$(( (PAGED_CODE_MAX - (code + SECTOR_SIZE - 1) / SECTOR_SIZE * SECTOR_SIZE) / SECTOR_SIZE ))
                [ "$log_sectors" -gt "$LOG_SECTORS_MAX" ] && log_sectors=$LOG_SECTORS_MAX
                if [ "$log_sectors" -gt 0 ]; then
                    slot_note="$slot_note · log $(( log_sectors * SECTOR_SIZE / 1024 )) KiB"
                else
                    slot_note="$slot_note · no room for a log"
                fi
            fi
            if [ -n "$slot_note" ]; then
                state="$state ($slot_note)"
            fi
        else
            base="$app.app"; code=-1; assets=0; vma="--"; budget=$OVERLAY_MAX; state="❌ NO BLOB"; fail=1
        fi
    else
        base="$app.app"; code=-1; assets=0; vma="--"; budget=$OVERLAY_MAX; state="❌ BUILD FAIL"; fail=1
        # The linker still emits a map when the overlay size assertion fails.
        # The container removes the previous map before building, so a compile
        # error cannot be mistaken for an overflow from an earlier attempt.
        mapfile="$APPS_DIR/$app/$app.map"
        if [ -f "$mapfile" ]; then
            map_size=$(awk '$1 == ".app" && $2 ~ /^0x[0-9a-fA-F]+$/ && $3 ~ /^0x[0-9a-fA-F]+$/ { print $3; exit }' "$mapfile")
            if grep -q '^\.leaf0 ' "$mapfile"; then
                # A paged app: its detail below shows which part does not fit.
                state="$state (big slot · paged · see detail)"
                paged_apps+=("$app"); paged_labels+=("$app.app")
            elif [[ "$map_size" =~ ^0x[0-9a-fA-F]+$ ]] && [ "$((map_size))" -gt "$OVERLAY_MAX" ]; then
                state="🚨 OVERFLOW (+$((map_size - OVERLAY_MAX)) B; $((map_size)) / $OVERLAY_MAX B)"
            fi
        fi
    fi
    files+=("$base"); sizes+=("$code"); vmas+=("$vma"); states+=("$state"); asset_sizes+=("$assets")
    budgets+=("$budget")
done

# --- paged apps: each part against its own limit ---
# A paged app has three limits, none of which the code-area total shows: the
# root (.data and .bss included) stays in the overlay before the leaf window,
# each leaf must fit the window, and the whole code area (directory, root,
# leaves) must fit a big slot. Everything is read from the app's link map, so
# the detail is there too when the link or the packing failed.
usage_pct() {   # size limit
    local bp=$(( ($1 * 10000 + $2 / 2) / $2 ))
    printf '%d.%02d%%' "$((bp / 100))" "$((bp % 100))"
}

paged_row() {   # label size limit
    local free=$(( $3 - $2 )) st="✅ OK"
    if [ "$free" -lt 0 ]; then
        st="🚨 OVERFLOW (+$(( -free )) B)"
    elif [ $(( $2 * 100 )) -ge $(( $3 * 98 )) ]; then
        st="⚠️  tight"
    fi
    printf '%-16s | %9d | %9d | %9d | %7s | %s\n' "$1" "$2" "$3" "$free" "$(usage_pct "$2" "$3")" "$st"
}

paged_report() {   # app label (the blob may be missing when the build failed; the map is not)
    local app=$1 label=$2 map="$APPS_DIR/$1/$1.map"
    local win root n=0 i size max=0 maxi=0 body off code names min_win max_win free room
    local -a leaf=() name=()
    [ -f "$map" ] || return 0
    win=$(awk '/LEAF_WIN_SIZE = / { print $1; exit }' "$map")
    root=$(awk '$1 == ".app" && $3 ~ /^0x[0-9a-fA-F]+$/ { print $3; exit }' "$map")
    [[ "$win" =~ ^0x[0-9a-fA-F]+$ && "$root" =~ ^0x[0-9a-fA-F]+$ ]] || return 0
    win=$((win)); root=$((root))
    while read -r i size; do
        leaf[$i]=$((size)); n=$((n + 1))
    done < <(awk '$1 ~ /^\.leaf[0-9]+$/ && $3 ~ /^0x[0-9a-fA-F]+$/ { print substr($1, 6), $3 }' "$map")
    [ "$n" -gt 0 ] || return 0
    # Optional leaf labels, in leaf order: LEAF_NAMES="..." in the app's build.sh.
    names=$(sed -n 's/^LEAF_NAMES="\([^"]*\)".*/\1/p' "$APPS_DIR/$app/build.sh")
    [ -n "$names" ] && read -r -a name <<< "$names"

    printf '\n%s · %d leaves · window %d B (LEAF_WIN_SIZE 0x%X) at overlay +0x%X\n' \
        "$label" "$n" "$win" "$win" "$((OVERLAY_MAX - win))"
    printf '%-16s | %9s | %9s | %9s | %7s | %s\n' \
        "Part" "Size (B)" "Limit (B)" "Free (B)" "Usage" "Status"
    printf '%-16s-+-%9s-+-%9s-+-%9s-+-%7s-+-%s\n' \
        "----------------" "---------" "---------" "---------" "-------" "----------"
    paged_row "root (+bss)" "$root" "$((OVERLAY_MAX - win))"

    # The code area, laid out as pack_app.py does: directory and leaf table,
    # the root, then each leaf from a 4-byte boundary.
    off=$(( (LEAF_DIR_SIZE + LEAF_ENTRY_SIZE * n + 3) & ~3 ))
    body=$root
    for ((i = 0; i < n; i++)); do
        size=${leaf[$i]:-0}
        paged_row "$(printf 'leaf%d %s' "$i" "${name[$i]:-}")" "$size" "$win"
        [ "$size" -gt "$max" ] && { max=$size; maxi=$i; }
        body=$(( ((body + 3) & ~3) + size ))
    done
    code=$(( off + body ))
    paged_row "code area" "$code" "$PAGED_CODE_MAX"

    # What the window could be, and what the slot could still take.
    min_win=$(( (max + 3) & ~3 )); max_win=$(( (OVERLAY_MAX - root) & ~3 ))
    if [ "$min_win" -le "$max_win" ]; then
        printf '   LEAF_WIN_SIZE fits from 0x%X (leaf%d, the largest) to 0x%X (end of the root)\n' \
            "$min_win" "$maxi" "$max_win"
    else
        printf '   no LEAF_WIN_SIZE fits: leaf%d (%d B) and the root (%d B) need %d B of the %d B overlay\n' \
            "$maxi" "$max" "$root" "$((min_win + root))" "$OVERLAY_MAX"
    fi
    free=$(( PAGED_CODE_MAX - code ))
    if [ "$free" -ge 0 ]; then
        room=$(( free / (win + LEAF_ENTRY_SIZE + 3) ))
        [ "$room" -gt $(( LEAF_MAX - n )) ] && room=$(( LEAF_MAX - n ))
        printf '   big slot: %d B free, room for %d more %s of up to %d B\n' \
            "$free" "$room" "$([ "$room" -eq 1 ] && echo leaf || echo leaves)" "$win"
    fi
}

# --- memory report (styled like the firmware Flash/RAM tables) ---
echo
printf '📦 Overlay apps (budget: %d B overlay · %d B paged code area · %d B assets per slot)\n' \
    "$OVERLAY_MAX" "$PAGED_CODE_MAX" "$ASSET_MAX"
printf '%-16s | %9s | %9s | %9s | %9s | %7s | %10s | %s\n' \
    "File" "Code (B)" "Code(KiB)" "Free (B)" "Free(KiB)" "Usage" "Assets (B)" "Status"
printf '%-16s-+-%9s-+-%9s-+-%9s-+-%9s-+-%7s-+-%10s-+-%s\n' \
    "----------------" "---------" "---------" "---------" "---------" "-------" "----------" "----------"
for i in "${!files[@]}"; do
    c=${sizes[$i]}; b=${budgets[$i]}
    if [ "$c" -ge 0 ]; then
        free=$(( b - c ))
        bp=$(( (c * 10000 + b / 2) / b ))
        ck100=$(( (c * 100 + 512) / 1024 ));  fk100=$(( (free * 100 + 512) / 1024 ))
        printf -v pct   '%d.%02d%%' "$((bp/100))" "$((bp%100))"
        printf -v ckib  '%d.%02d'   "$((ck100/100))" "$((ck100%100))"
        printf -v fkib  '%d.%02d'   "$((fk100/100))" "$((fk100%100))"
        a=${asset_sizes[$i]}; [ "$a" -gt 0 ] || a="-"
        printf '%-16s | %9d | %9s | %9d | %9s | %7s | %10s | %s\n' \
            "${files[$i]}" "$c" "$ckib" "$free" "$fkib" "$pct" "$a" "${states[$i]}"
    else
        printf '%-16s | %9s | %9s | %9s | %9s | %7s | %10s | %s\n' \
            "${files[$i]}" "-" "-" "-" "-" "-" "-" "${states[$i]}"
    fi
done

# --- aggregate successful builds once for the table and final summary ---
tot_code=0; tot_free=0; tot_assets=0; tot_budget=0; built=0
for i in "${!files[@]}"; do
    c=${sizes[$i]}
    [ "$c" -ge 0 ] || continue
    tot_code=$(( tot_code + c )); tot_free=$(( tot_free + ${budgets[$i]} - c ))
    tot_budget=$(( tot_budget + ${budgets[$i]} ))
    tot_assets=$(( tot_assets + ${asset_sizes[$i]} )); built=$(( built + 1 ))
done

# --- totals row (only meaningful with more than one app) ---
if [ "${#files[@]}" -gt 1 ]; then
    printf '%-16s-+-%9s-+-%9s-+-%9s-+-%9s-+-%7s-+-%10s-+-%s\n' \
        "----------------" "---------" "---------" "---------" "---------" "-------" "----------" "----------"
    if [ "$built" -gt 0 ]; then
        # Usage = average fill of the built apps (total code / sum of budgets).
        bp=$(( (tot_code * 10000 + tot_budget / 2) / tot_budget ))
        ck100=$(( (tot_code * 100 + 512) / 1024 ));  fk100=$(( (tot_free * 100 + 512) / 1024 ))
        printf -v pct   '%d.%02d%%' "$((bp/100))" "$((bp%100))"
        printf -v ckib  '%d.%02d'   "$((ck100/100))" "$((ck100%100))"
        printf -v fkib  '%d.%02d'   "$((fk100/100))" "$((fk100%100))"
        tstate="$built/${#files[@]} apps, avg usage"
        printf '%-16s | %9d | %9s | %9d | %9s | %7s | %10d | %s\n' \
            "TOTAL" "$tot_code" "$ckib" "$tot_free" "$fkib" "$pct" "$tot_assets" "$tstate"
    else
        printf '%-16s | %9s | %9s | %9s | %9s | %7s | %10s | %s\n' \
            "TOTAL" "-" "-" "-" "-" "-" "-" "0/${#files[@]} apps"
    fi
fi

if [ "${#paged_apps[@]}" -gt 0 ]; then
    echo
    printf '📚 Paged app detail: root <= %d B - window, each leaf <= window, code area <= %d B\n' \
        "$OVERLAY_MAX" "$PAGED_CODE_MAX"
    for i in "${!paged_apps[@]}"; do
        paged_report "${paged_apps[$i]}" "${paged_labels[$i]}"
    done
fi

echo
if [ "$fail" -eq 0 ]; then
    if [ "${#files[@]}" -eq 1 ]; then
        echo "🎉 App ${files[0]} built successfully  ->  $OUT_DIR/"
    else
        echo "🎉 All ${#files[@]} apps built successfully  ->  $OUT_DIR/"
    fi
else
    echo "⚠️  Some apps failed or overflowed — see the table above."
fi

echo
if [ "$built" -gt 0 ]; then
    super_total=$(( tot_code + tot_assets ))
    apps_k100=$(( (tot_code * 100 + 512) / 1024 ))
    assets_k100=$(( (tot_assets * 100 + 512) / 1024 ))
    super_k100=$(( (super_total * 100 + 512) / 1024 ))
    printf '✨ Super total (%d/%d apps)\n' "$built" "${#files[@]}"
    printf '   Apps          %9d B  (%d.%02d KiB)\n' \
        "$tot_code" "$((apps_k100/100))" "$((apps_k100%100))"
    printf ' + Assets        %9d B  (%d.%02d KiB)\n' \
        "$tot_assets" "$((assets_k100/100))" "$((assets_k100%100))"
    printf ' = Apps + assets %9d B  (%d.%02d KiB)\n' \
        "$super_total" "$((super_k100/100))" "$((super_k100%100))"
else
    printf '✨ Super total unavailable (0/%d apps built)\n' "${#files[@]}"
fi
exit $fail
