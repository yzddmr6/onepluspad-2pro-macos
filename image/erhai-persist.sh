#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# What this tablet has no persistent store for, kept on the Data volume across restarts:
#   - NVRAM variables. There is no NVRAM controller, so the system's writes (display brightness at startup, the startup
#     sound, the login window's language, ...) lived in memory only. The variables the loader and kernel provide at boot
#     are left alone; every other variable is saved while the system runs and at shutdown, and set again at the next boot.
#   - The last known time. With the build time it is the floor for a boot without a network whose RTC has no valid
#     offset yet (erhai-state.sh applies it early); the kernel then writes the RTC offset from it.
# And, once per Data volume, the computer's own name from its Wi-Fi address, so that tablets on one network differ.
set -u
# The saved variables include the Wi-Fi networks macOS keeps in NVRAM (preferred-networks): root only.
umask 077
dir=/private/var/db/erhai-persist
saved=$dir/nvram.txt
baseline=$dir/nvram-boot.txt
clock=/private/var/db/erhai-clock
/bin/mkdir -p "$dir" && /bin/chmod 700 "$dir"

say() { printf 'erhai-persist: %s\n' "$*"; }

# nvram -p prints NAME<tab>VALUE, binary values percent-encoded; nvram -f reads the same lines back.
current() { /usr/sbin/nvram -p 2>/dev/null | /usr/bin/awk -F '\t' 'NF >= 2'; }

# The variables set this boot before us, and those the kernel writes for itself, are not ours to keep.
keep() {
    /usr/bin/awk -F '\t' -v base="$baseline" '
        BEGIN { while ((getline line < base) > 0) { split(line, f, "\t"); skip[f[1]] = 1 } }
        !($1 in skip) && $1 != "boot-args" && $1 != "aapl,panic-info" && $1 !~ /^panicmedic/'
}

save() {
    current | keep > "$saved.new" && /bin/mv -f "$saved.new" "$saved"
}

# A new boot: record what the loader and kernel set, then put back what earlier boots kept.
session=$(/usr/sbin/sysctl -n kern.bootsessionuuid 2>/dev/null)
if [ "$session" != "$(/bin/cat "$dir/session" 2>/dev/null)" ]; then
    current > "$baseline"
    if [ -s "$saved" ]; then
        keep < "$saved" > "$dir/restore.txt"
        # One at a time: nvram -f stops at the first variable it may not set (some belong to entitled system daemons), and a
        # failed whole restore left nothing to save, so everything was lost at the next save. A variable not taken is dropped.
        restored=0 refused=
        while IFS= read -r line; do
            printf '%s\n' "$line" > "$dir/one.txt"
            if /usr/sbin/nvram -f "$dir/one.txt" 2>/dev/null; then
                restored=$((restored + 1))
            else
                refused="$refused ${line%%	*}"
            fi
        done < "$dir/restore.txt"
        /bin/rm -f "$dir/one.txt"
        [ -s "$dir/restore.txt" ] && say "restored $restored NVRAM variable(s)${refused:+; not taken:$refused}"
    fi
    printf '%s\n' "$session" > "$dir/session"
fi

# Once per Data volume: a name from the last two bytes of the Wi-Fi address (the hardware UUID without one), so that tablets
# on one network differ. Only a name macOS would have generated on its own is replaced; a name already chosen by the user is
# kept. scutil --get exits 1 with "<key>: not set" when the key is absent. The macOS defaults are the model marketing names,
# Setup Assistant's "<user>'s <model>" (ASCII or typographic apostrophe), and either with the " (N)" network-conflict suffix.
default_name() {
    base=$(printf '%s' "$1" | /usr/bin/sed -E 's/ \([0-9]+\)$//')
    [ -z "$(printf '%s' "$base" | /usr/bin/tr -d '[:space:]')" ] && return 0
    for model in Mac MacBook "MacBook Air" "MacBook Pro" "Mac mini" "Mac Studio" "Mac Pro" iMac "iMac Pro"; do
        case "$base" in
            "$model" | *"'s $model" | *"’s $model") return 0 ;;
        esac
    done
    [ "$base" = localhost ] && return 0
    return 1
}

if [ ! -f "$dir/named" ]; then
    name=$(/usr/sbin/scutil --get ComputerName 2>&1)
    status=$?
    if [ "$status" -ne 0 ]; then
        case "$name" in
            *"not set"*) name= ; status=0 ;;
            # Any other scutil failure decides nothing: no rename, no marker, retry on the next start.
            *) say "computer name unreadable ($name); left as it is" ;;
        esac
    fi
    if [ "$status" -eq 0 ]; then
        if ! default_name "$name"; then
            /usr/bin/touch "$dir/named"
            say "computer name $name was set before; kept"
        else
            mac=$(/usr/sbin/ioreg -p IODeviceTree -n chosen -r -d 1 |
                /usr/bin/sed -n 's/.*"mac-address-wifi0" = <\([0-9a-fA-F]\{12\}\)>.*/\1/p' | /usr/bin/head -n 1)
            suffix=$(printf '%s' "$mac" | /usr/bin/cut -c9-12 | /usr/bin/tr a-f A-F)
            if [ -z "$suffix" ]; then
                suffix=$(/usr/sbin/ioreg -rd1 -c IOPlatformExpertDevice |
                    /usr/bin/sed -n 's/.*"IOPlatformUUID" = "\([0-9A-F]\{4\}\).*/\1/p' | /usr/bin/head -n 1)
            fi
            if [ -n "$suffix" ] && /usr/sbin/scutil --set ComputerName "OnePlus Pad 2 Pro ($suffix)" &&
                /usr/sbin/scutil --set LocalHostName "OnePlus-Pad-2-Pro-$suffix"; then
                /usr/bin/touch "$dir/named"
                say "computer name OnePlus Pad 2 Pro ($suffix), local host name OnePlus-Pad-2-Pro-$suffix"
            fi
        fi
    fi
fi

# Once per Data volume: earlier Data seeds disabled com.apple.apsd in disabled.plist and passed it to
# org.erhai.offline-services.plist. On upgrade, re-enable com.apple.apsd and drop it from that job's
# ProgramArguments while keeping com.apple.security.cryptexd disabled and respecting manual disables.
offline_plist=/Library/LaunchDaemons/org.erhai.offline-services.plist
apsd_plist=/System/Library/LaunchDaemons/com.apple.apsd.plist
if [ ! -f "$dir/apsd-migrated" ]; then
    if [ ! -f "$offline_plist" ]; then
        /usr/bin/touch "$dir/apsd-migrated"
    elif /usr/bin/plutil -convert xml1 -o "$dir/offline.xml" "$offline_plist" 2>/dev/null; then
        /usr/bin/awk '
            /<key>ProgramArguments<\/key>/ { seen_key = 1; print; next }
            seen_key && /<array>/ { seen_key = 0; in_arr = 1; print; next }
            seen_key && !/^[[:space:]]*$/ { seen_key = 0 }
            in_arr && /<\/array>/ { in_arr = 0; print; next }
            in_arr && /^[[:space:]]*<string>com\.apple\.apsd<\/string>[[:space:]]*$/ { removed = 1; next }
            { print }
            END { exit(removed ? 0 : 10) }
        ' "$dir/offline.xml" > "$dir/offline.xml.new"
        rc=$?
        if [ "$rc" -eq 10 ]; then
            /bin/rm -f "$dir/offline.xml" "$dir/offline.xml.new"
            /usr/bin/touch "$dir/apsd-migrated"
        elif [ "$rc" -eq 0 ] &&
            /usr/bin/plutil -convert binary1 -o "$dir/offline.plist.new" "$dir/offline.xml.new" 2>/dev/null &&
            /bin/chmod 644 "$dir/offline.plist.new"; then
            if /bin/launchctl enable system/com.apple.apsd 2>/dev/null &&
                /bin/mv -f "$dir/offline.plist.new" "$offline_plist"; then
                if ! /bin/launchctl print system/com.apple.apsd >/dev/null 2>&1 && [ -f "$apsd_plist" ]; then
                    /bin/launchctl bootstrap system "$apsd_plist" 2>/dev/null || true
                fi
                /usr/bin/touch "$dir/apsd-migrated"
                say "re-enabled com.apple.apsd and updated $offline_plist (kept com.apple.security.cryptexd disabled)"
            else
                say "com.apple.apsd migration deferred (launchctl or plist update failed); retrying next boot"
            fi
            /bin/rm -f "$dir/offline.xml" "$dir/offline.xml.new" "$dir/offline.plist.new"
        else
            /bin/rm -f "$dir/offline.xml" "$dir/offline.xml.new" "$dir/offline.plist.new"
            say "failed to prepare updated $offline_plist; left as it is"
        fi
    else
        /bin/rm -f "$dir/offline.xml"
        say "$offline_plist unreadable; com.apple.apsd left as it is"
    fi
fi

trap 'save; /usr/bin/touch "$clock"; exit 0' TERM INT HUP
/usr/bin/touch "$clock"
ticks=0
while :; do
    if ! current | keep | /usr/bin/cmp -s - "$saved" 2>/dev/null; then
        save
    fi
    ticks=$((ticks + 1))
    if [ "$ticks" -ge 10 ]; then
        /usr/bin/touch "$clock"
        ticks=0
    fi
    /bin/sleep 60 &
    wait $!
done
