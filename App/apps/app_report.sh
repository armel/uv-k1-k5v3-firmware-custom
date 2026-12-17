# Result line of an app's build.sh, sourced from it once the .app is packed
# (safe under set -euo pipefail):
#
#   . ../app_report.sh
#   app_report "$APP_NAME" "${OUT}.app"              # a classic app
#   app_report "$APP_NAME" "${OUT}.app" "${APP}.bin" # a paged app: its root
#
# Everything comes from the packed header (app_header_t, app_overlay.h):
# the app's size is its code in whole 4 KiB pages of the app pool plus the
# record log sectors it keeps (APP_FLAG_LOG): a 4 KB app, a paged app of 8,
# 12 or 16 KB, ACARS RX's 4 KiB of code and 8 KiB of log a 12 KB app. The
# percentage is its code against that size. The flags also tell a paged app
# (APP_FLAG_PAGED: its root against the overlay minus LEAF_WIN_SIZE, its
# largest leafN.bin against the window). The header page and the assets come
# on top in the pool: compile-app.sh's table gives them.
#
#   ✅ Sokoban         2588 B  ( 63% of   4 KB)  ->  Sokoban.app
#   ✅ ACARS RX        3648 B  ( 29% of  12 KB)  ->  ACARSRX.app      (log 8 KB)
#   ✅ Sonde          10562 B  ( 85% of  12 KB)  ->  Sonde.app        (paged · root 1268/1920 B · 5 leaves, largest 1992/2176 B)

app_report() {
    local name=$1 app=$2 root_bin=${3:-}
    local code flags pages pct extra="" log
    code=$(od -An -tu4 -j8 -N4 "$app" | tr -d ' ')      # app_header_t.code_size
    flags=$(od -An -tu2 -j18 -N2 "$app" | tr -d ' ')    # app_header_t.flags
    log=$(( (flags >> 4) & 15 ))                        # APP_FLAG_LOG, 4 KiB sectors
    pages=$(( (code + 4095) / 4096 + log ))
    pct=$(( code * 100 / (pages * 4096) ))
    if (( flags & 0x1000 )) && [ -n "$root_bin" ]; then  # APP_FLAG_PAGED
        local win=$(( LEAF_WIN_SIZE )) leaves=0 big=0 size leaf
        for leaf in leaf[0-9]*.bin; do
            [ -f "$leaf" ] || continue
            leaves=$(( leaves + 1 ))
            size=$(( $(wc -c < "$leaf") ))
            if (( size > big )); then big=$size; fi
        done
        extra="paged · root $(( $(wc -c < "$root_bin") ))/$(( 4096 - win )) B"
        extra+=" · $leaves leaves, largest $big/$win B"
    fi
    if (( log )); then extra="${extra:+$extra · }log $(( log * 4 )) KB"; fi
    if [ -n "$extra" ]; then
        printf '\r  ✅ %-13s %6d B  (%3d%% of %3d KB)  ->  %-16s (%s)\n' \
               "$name" "$code" "$pct" "$(( pages * 4 ))" "$(basename "$app")" "$extra"
    else
        printf '\r  ✅ %-13s %6d B  (%3d%% of %3d KB)  ->  %s\n' \
               "$name" "$code" "$pct" "$(( pages * 4 ))" "$(basename "$app")"
    fi
}
