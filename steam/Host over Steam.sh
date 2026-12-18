#!/bin/sh
# Plays MM Online over Steam: hosts a game with MMSteamLink. See README-Steam.md.
SELF="$(cd "$(dirname "$0")" && pwd)/$(basename "$0")"
cd "$(dirname "$SELF")" || exit 1
# Unzipping often drops the executable bit.
chmod +x MMSteamLink MMOnlineServer 2ship.appimage 2>/dev/null
# Started by Steam (a non-Steam game shortcut) without a terminal: log to a file.
if [ -n "$SteamAppId$SteamGameId" ] && [ ! -t 1 ]; then
    exec ./MMSteamLink host "$@" >MMSteamLink.log 2>&1
fi
# Double-clicked in a file manager: open a terminal for it.
if [ ! -t 1 ] && [ -z "$MMSTEAMLINK_IN_TERMINAL" ]; then
    export MMSTEAMLINK_IN_TERMINAL=1
    for t in konsole gnome-terminal xfce4-terminal x-terminal-emulator xterm; do
        command -v "$t" >/dev/null 2>&1 || continue
        if [ "$t" = gnome-terminal ]; then exec "$t" -- "$SELF" "$@"; else exec "$t" -e "$SELF" "$@"; fi
    done
fi
./MMSteamLink host "$@"
printf 'Press Enter to close.'
read -r _
