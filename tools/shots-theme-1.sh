#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# tools/shots-theme-1.sh: [theme-1] one picture of every window, dialog, Settings page and menu of the
# program, with the demo core (frozen data), offscreen, at one interface scale and in one theme.
# Used twice: to prove that the Classic theme is pixel-identical to the look before themes (run it
# with the old and the new program and compare the folders with tests/ui/imgtools/same.py), and to
# look at every window in the other themes.
#
#   tools/shots-theme-1.sh <out-dir> <octomx program> [scale %: 100 | 125 | 150 ...] [theme id] [only regex]
#
# Every popup menu is also saved on its own as <shot>.menuN.png, every open dialog as
# <shot>.<objectName>.png (the script driver's "shot"). Nothing is written outside <out-dir>.
set -uo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
OUT=$(realpath -m "${1:?usage: tools/shots-theme-1.sh <out-dir> <octomx> [scale] [theme] [only]}")
EXE=$(realpath "${2:?octomx program}")
SCALE=${3:-100}
THEME=${4:-}
ONLY=${5:-}
mkdir -p "$OUT"
WORK=$OUT/.work
rm -rf "$WORK"; mkdir -p "$WORK"
cat > "$WORK/offscreen.json" <<'EOF'
{ "synchronousWindowSystemEvents": false, "windowFrameMargins": false,
  "screens": [ { "name": "shot", "x": 0, "y": 0, "width": 2880, "height": 1800,
                 "logicalDpi": 96, "logicalBaseDpi": 96, "dpr": 1 } ] }
EOF
cat > "$WORK/release.json" <<'EOF'
{"tag_name":"v6.3.0","name":"OctoMX 6.03","draft":false,"prerelease":false,
 "html_url":"https://github.com/robtacconelli/OctoMX/releases/tag/v6.3.0",
 "body":"## What's new\n\n* Themes\n* Columns that always fill the list",
 "assets":[{"name":"OctoMX-6.03-linux-x86_64.tar.xz","browser_download_url":"https://github.com/robtacconelli/OctoMX/releases/download/v6.3.0/OctoMX-6.03-linux-x86_64.tar.xz","size":30000000},
           {"name":"SHA256SUMS","browser_download_url":"https://github.com/robtacconelli/OctoMX/releases/download/v6.3.0/SHA256SUMS","size":200},
           {"name":"SHA256SUMS.sig","browser_download_url":"https://github.com/robtacconelli/OctoMX/releases/download/v6.3.0/SHA256SUMS.sig","size":140}]}
EOF
export LC_ALL=C.UTF-8 MX_DIGIT_GROUPING=space MX_OS_INTEGRATION=fake MX_FAKE_TRAY=1 MX_OVERLAY_DISCOVERY=0 MX_PORT_MAPPING=0
export MX_UI_SCALE=$SCALE MX_OS_ROOT=$WORK/osroot XDG_RUNTIME_DIR=$WORK HOME=$WORK/home
mkdir -p "$HOME" "$MX_OS_ROOT"
export QT_QPA_PLATFORM="offscreen:configfile=$WORK/offscreen.json"

# a client size in design pixels, scaled
sz() { echo "$(( $1 * SCALE / 100 ))x$(( $2 * SCALE / 100 ))"; }

# shot <name> <design WxH> <extra settings json members or empty> <script lines...>
shot() {
    local name=$1 size=$2 extra=$3; shift 3
    [[ -n "$ONLY" && ! "$name" =~ $ONLY ]] && return 0
    local prof=$WORK/prof-$name
    rm -rf "$prof"; mkdir -p "$prof"
    local json='"ui/chatWarningDisabled":true,"transfers/incomingDir":"E:/New"'
    [ -n "$THEME" ] && json+=",\"ui/theme\":\"$THEME\""
    [ -n "$extra" ] && json+=",$extra"
    echo "{$json}" > "$prof/settings.json"
    local script=$WORK/$name.script
    : > "$script"
    for l in "$@"; do echo "${l//@W@/$WORK}" >> "$script"; done
    grep -q '^shot ' "$script" || echo "shot $OUT/$name.png" >> "$script"
    echo "quit" >> "$script"
    local w=${size%x*} h=${size#*x}
    if ! timeout 120 "$EXE" --profile "$prof" --demo-frozen --no-wizard --size "$(sz "$w" "$h")" \
            --script "$script" > "$WORK/$name.log" 2>&1; then
        echo "FAILED: $name (see $WORK/$name.log)"; tail -3 "$WORK/$name.log"
    else
        echo "ok: $name"
    fi
}

MP3='"search/defaultType":"MP3 Audio - Any Bitrate","ui/settingsMigrated":1'
ARTIST=("page search" "type searchText velorine" "key searchText Return" "wait 600")
FERRY="Gooseberry Big Band - Moonlit"

shot networks_wpn      1024x689 '"identity/primaryConnection":true' "page networks" "subtab wpn" "wait 200"
shot networks_other    1024x689 "" "page networks" "subtab other" "wait 200"
shot search_idle       1024x714 "$MP3" "page search" "type searchText Linux" "key searchText Return" "wait 300"
shot search_artist     841x660  "$MP3" "${ARTIST[@]}"
shot search_nonmp3     1024x714 "" "page search" "type searchText health" "key searchText Return" "wait 600" "expand-row searchResults 0" "select-row searchResults 1" "wait 100"
shot search_networks   1024x714 "$MP3" "page search" "click searchNetworks" "wait 200"
shot search_bitrate    1024x714 "$MP3" "page search" "click searchFileType" "wait 100" "menu-pick MP3 only (.mp3)" "wait 100" "menu-pick Bitrate at least" "wait 200"
shot search_dangerous  1024x714 "" "page search" "type searchText big buck bunny" "key searchText Return" "wait 600" "dblclick-text searchResults .avi.exe" "wait 400"
shot transfers_1024    1024x689 "" "page transfers" "wait 300"
shot transfers_narrow  640x600  "" "page transfers" "wait 300"   # the button rows wrap (iss-10)
# switching live: to Modern Dark and to Modern Light while the window is open, and there and back again
# (live_back must equal transfers_1024 in the theme the run started with)
shot live_dark         1024x689 "" "page transfers" "wait 200" "set ui/theme modern-dark" "wait 400"
shot live_light        1024x689 "" "page transfers" "wait 200" "set ui/theme modern-light" "wait 400"
shot live_back         1024x689 "" "page transfers" "wait 200" "set ui/theme modern-dark" "wait 300" "set ui/theme ${THEME:-classic}" "wait 400"
shot transfers_filemenu 1024x689 "" "page transfers" "context-menu-text downloadList $FERRY" "wait 200"
shot transfers_delete  1024x689 "" "page transfers" "context-menu-text downloadList $FERRY" "wait 100" "menu-pick Delete File..." "wait 400"
shot transfers_dlafs   1024x689 "" "page transfers" "click dlAfs" "wait 200"
shot hotlist_pane      1024x689 "" "page transfers" "hotlist on" "wait 300"
shot hotlist_options   1024x689 "" "page transfers" "hotlist on" "wait 200" "click hotlistOptions" "wait 200"
shot system_menu       1024x689 "" "page networks" "system-menu" "wait 200"
shot tray_menu         1024x689 "" "page networks" "tray-menu" "wait 200"
shot help_menu         1024x689 "" "page networks" "help-menu" "wait 200"
shot settings_menu     1024x689 "" "page networks" "settings-menu" "wait 200"
shot close_prompt      1024x689 "" "page networks" "close-window" "wait 400"
shot chat_warning      1024x689 '"ui/chatWarningDisabled":false' "page chat" "wait 400"
shot chat_list         1024x689 "" "page chat" "wait 300" "select-row channelList 2" "wait 100"
shot chat_room         1013x707 "" "page chat" "wait 200" "join OctoMX Help_49717657BABE" "wait 300"
shot chat_commands     1024x689 "" "page chat" "wait 200" "join OctoMX Help_49717657BABE" "wait 200" "click chatCommands" "wait 200"
shot shared            796x600  "" "page shared" "wait 200"
shot shared_menu       796x600  "" "page shared" "context-menu sharedList 0" "wait 200"
shot shared_browse     796x600  "" "page shared" "click sharedShareFolder" "wait 400"
shot shared_types      796x600  "" "page shared" "click sharedFileTypes" "wait 300"
shot bandwidth         901x629  "" "page bandwidth" "wait 300"
shot browse            1024x689 "" "page transfers" "open-browse zqvtra662_44120" "wait 400"
shot whois             1024x689 "" "page transfers" "open-whois zqvtra662_44120" "wait 400"
shot pm                1024x689 "" "page transfers" "open-pm zqvtra662_44120" "wait 400"
shot ignored           1024x689 "" "page networks" "click btnIgnored" "wait 300"
shot about             1024x689 "" "page networks" "update-about" "wait 500"
shot conntest          1024x689 "" "page networks" "open-conntest" "wait 600"
shot problem_report    1024x689 "" "page networks" "help-menu" "wait 100" "menu-pick Problem Report..." "wait 600"
shot wizard0           1024x689 "" "wizard" "wait 300"
shot wizard1           1024x689 "" "wizard 1" "wait 300"
shot wizard2           1024x689 "" "wizard 2" "wait 300"
shot wizard3           1024x689 "" "wizard 3" "wait 300"
shot file_download     1024x714 "$MP3" "${ARTIST[@]}" "select-row searchResults 12" "click searchManualResume" "wait 400"
for k in notify ask progress ready failed updated; do
    shot "update_$k"   1024x689 "" "update-demo $k @W@/release.json" "wait 400"
done
for p in appearance appearance/themes appearance/main appearance/wpn appearance/other appearance/servermsgs \
         appearance/library appearance/channellist appearance/channel appearance/interface appearance/search \
         appearance/private appearance/ignored appearance/transfers appearance/bandwidth \
         connection connection/outgoing connection/incoming connection/options wpn wpn/overlay other bt bt/seeding \
         bt/trackers i2p i2p/overlay i2p/tunnels ed2k ed2k/connections kad gnutella gnutella/uploads soulseek http web rats api \
         messages messages/private messages/autoreply library library/sharing library/hashing channels channels/options \
         search search/options search/networks transfers transfers/queuing transfers/downloads transfers/uploads throttle \
         throttle/schedule launching launching/preview launching/options misc/links misc misc/system misc/interface advanced; do
    shot "settings_${p//\//_}" 1024x689 "" "settings $p" "wait 250"
done
echo "shots in $OUT"
