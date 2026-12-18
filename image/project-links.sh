#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Shared Data directories (/usr/local/bin, /Applications, ...) hold only links to the project image, which a new boot bundle
# replaces as a whole; keep them to the image's list (OLD<tab>NEW, paths without the leading slash). On the running system, the
# system jobs this tablet cannot run (the image's disabled-jobs) stay disabled in launchd's overrides, which only a new install
# seeds: a job that is loaded but cannot start keeps its clients waiting on its services instead of failing their lookups. The
# list as last applied is kept on the Data volume, so that a job a later image no longer lists is enabled again. And
# bluetoothd's scan enhancements stay on: with them off (as 0.11.0 seeded) Classic inquiry and pairing fail. Its GATT MTU is
# 512: the detached keyboard cover's HID report map is 567 bytes, over ATT's 512-byte attribute limit, and at an MTU of 517
# bluetoothd hands HID only the first 516 bytes, while at 512 it reads the whole map.
set -u
list=${1:-/opt/erhai/share/relocated}
root=${2:-}
jobs=/opt/erhai/share/disabled-jobs
applied=/private/var/db/erhai-disabled-jobs
tab=$(printf '\t')
while IFS="$tab" read -r old new; do
    [ -n "$old" ] && [ -n "$new" ] || continue
    if [ "$(/usr/bin/readlink "$root/$old" 2>/dev/null)" != "/$new" ]; then
        /bin/mkdir -p "$root/$(/usr/bin/dirname "$old")" && /bin/ln -sfn "/$new" "$root/$old" &&
            printf 'project-links: /%s -> /%s\n' "$old" "$new"
    fi
done < "$list"
# A link to a program that a newer image no longer has.
for entry in "$root"/usr/local/bin/* "$root"/Applications/*; do
    [ -L "$entry" ] || continue
    target=$(/usr/bin/readlink "$entry")
    case $target in
    /opt/erhai/*) [ -e "$root$target" ] || { /bin/rm -f "$entry"; printf 'project-links: removed %s\n' "$entry"; } ;;
    esac
done
[ -z "$root" ] || exit 0
# Only jobs that this list disabled: launchd's overrides also hold the user's choices (Remote Login, Screen Sharing, ...).
[ -f "$applied" ] && while read -r job; do
    [ -n "$job" ] || continue
    /usr/bin/grep -qxF "$job" "$jobs" ||
        { /bin/launchctl enable "system/$job" && printf 'project-links: enabled %s\n' "$job"; }
done < "$applied"
disabled=$(/bin/launchctl print-disabled system)
while read -r job; do
    [ -n "$job" ] || continue
    case $disabled in
    *"\"$job\" => disabled"*) ;;
    *) /bin/launchctl disable "system/$job" && printf 'project-links: disabled %s\n' "$job" ;;
    esac
    # A running one goes at the next boot: stopping watchdogd panics the kernel.
    state=$(/bin/launchctl print "system/$job" 2>/dev/null) || continue
    case $state in
    *"state = running"*) ;;
    *) /bin/launchctl bootout "system/$job" && printf 'project-links: removed %s\n' "$job" ;;
    esac
done < "$jobs"
/bin/cp "$jobs" "$applied.new" && /bin/mv -f "$applied.new" "$applied"
bt=/Library/Preferences/com.apple.MobileBluetooth.debug
/usr/bin/defaults read "$bt" ScanEnhancements 2>/dev/null | /usr/bin/grep -q DisableScanEnhancements &&
    /usr/bin/defaults delete "$bt" ScanEnhancements && printf 'project-links: %s ScanEnhancements removed\n' "$bt"
/usr/bin/defaults read "$bt" GATT 2>/dev/null | /usr/bin/grep -q 'MTU = 512;' ||
    { /usr/bin/defaults write "$bt" GATT -dict-add MTU -int 512 && printf 'project-links: %s GATT MTU 512\n' "$bt"; }
kb=/Library/Preferences/com.apple.keyboardtype
/usr/bin/defaults read "$kb" keyboardtype 2>/dev/null | /usr/bin/grep -q '"1-1575-0" = 40;' ||
    { /usr/bin/defaults write "$kb" keyboardtype -dict-add 1-1575-0 -int 40 && printf 'project-links: %s 1-1575-0 ANSI\n' "$kb"; }
