#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Shared Data directories (/usr/local/bin, /Applications, ...) hold only links to the project image, which a new boot bundle
# replaces as a whole; keep them to the image's list (OLD<tab>NEW, paths without the leading slash). On the running system, the
# jobs that do harm on this tablet (the image's disabled-jobs) stay disabled in launchd's overrides, which only a new install
# seeds: a job that is loaded but cannot start keeps its clients waiting on its services instead of failing their lookups. The
# list as last applied is kept on the Data volume, so that a job a later image no longer lists is enabled again. bluetoothd's
# GATT MTU is 512: the detached keyboard cover's HID report map is 567 bytes, over ATT's 512-byte attribute limit, and at an
# MTU of 517 bluetoothd hands HID only the first 516 bytes, while at 512 it reads the whole map. Screen Sharing's High
# Performance mode needs an HEVC 4:4:4 encoder and the video encoder does Main and Main 10 only; with
# preventHighPerformanceConnections set, screensharingd leaves High Performance out of what it offers viewers, which then
# connect in Standard mode. AirPlay's screen mirroring over AVConference always picks 4:4:4, so AVConferenceBasedScreenMirroring
# is 0; the path that is left sends 4:4:4 to receivers that take it unless senderSupports4k60444 is 0, and asks for Apple's own
# HEVC encoder by name unless wirelessdisplay_encoder_codec_type names a codec: avc1, which every receiver takes.
# AirDrop's pairing codes are off unless the user turned them on: with them on, macOS 27 lists a device of the same Apple
# Account only through Apple's device registration, which this tablet cannot have, and drops the way that recognizes it by the
# account's certificate.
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
for entry in "$root"/usr/local/bin/* "$root"/Applications/* "$root/Library/Input Methods"/*; do
    [ -L "$entry" ] || continue
    target=$(/usr/bin/readlink "$entry")
    case $target in
    /opt/erhai/*) [ -e "$root$target" ] || { /bin/rm -f "$entry"; printf 'project-links: removed %s\n' "$entry"; } ;;
    esac
done
[ -z "$root" ] || exit 0
# Apple's template of the Data volume, which the System volume carries: an installation fills a new Data volume from it
# (image/data-template.sh), and an update that replaced the System volume brings its own. Once for each system build, the
# Data volume follows it. What System Integrity Protection keeps for Apple's installers alone (a template path that
# rootless.conf gives no owner, less the paths in it that it gives a service or leaves open) becomes the template's: new
# entries added, changed ones replaced, those the template no longer has removed. Everywhere else only what the Data volume has
# no entry for is copied in, and every firmlink gets its target; what is there stays.
build=$(/usr/bin/sw_vers -buildVersion)
stamp=/private/var/db/erhai-data-template
data=/System/Volumes/Data
template=/System/Library/Templates/Data
nl='
'
if [ -n "$build" ] && [ "$(/bin/cat "$stamp" 2>/dev/null)" != "$build" ]; then
    apple= others=
    while IFS= read -r line; do
        path=${line##*"$tab"}
        case $line in '#'*) continue ;; esac
        case $path in "$template"/*) ;; *) continue ;; esac
        if [ -z "${line%%"$tab"*}" ]; then apple=$apple${path#"$template"/}$nl; else others=$others${path#"$template"/}$nl; fi
    done < /System/Library/Sandbox/rootless.conf
    # Whether a template path is one that rootless.conf leaves to a service or open; whether such a path is below it.
    claimed() { printf '%s' "$others" | { while IFS= read -r other; do [ "$other" = "$1" ] && exit 0; done; exit 1; }; }
    holds() { printf '%s' "$others" | { while IFS= read -r other; do case $other in "$1"/*) exit 0 ;; esac; done; exit 1; }; }
    mirror() (
        if holds "$1"; then
            { [ -d "$template/$1" ] && (cd "$template/$1" && /bin/ls -A); [ -d "$data/$1" ] && (cd "$data/$1" && /bin/ls -A); } |
                /usr/bin/sort -u | while IFS= read -r child; do claimed "$1/$child" || mirror "$1/$child"; done
            exit 0
        fi
        if [ ! -e "$template/$1" ] && [ ! -L "$template/$1" ]; then
            /bin/rm -rf "$data/$1" && printf 'project-links: removed /%s\n' "$1"
            exit 0
        fi
        if [ -d "$data/$1" ] && [ ! -L "$data/$1" ] && [ -d "$template/$1" ] && [ ! -L "$template/$1" ]; then
            (cd "$data/$1" && /usr/bin/find . -depth -print) | while IFS= read -r entry; do
                [ -e "$template/$1/$entry" ] || [ -L "$template/$1/$entry" ] ||
                    { /bin/rm -rf "$data/$1/$entry" && printf 'project-links: removed /%s\n' "$1/${entry#./}"; }
            done
        else
            /bin/rm -rf "$data/$1"
        fi
        if [ -L "$template/$1" ]; then
            /bin/ln -s "$(/usr/bin/readlink "$template/$1")" "$data/$1"
        else
            /usr/bin/ditto "$template/$1" "$data/$1"
        fi && printf 'project-links: /%s follows the system\n' "$1"
    )
    printf '%s' "$apple" | while IFS= read -r path; do
        { [ -e "$template/$path" ] || [ -L "$template/$path" ]; } && mirror "$path"
    done
    (cd "$template" && /usr/bin/find . -print) | while IFS= read -r path; do
        [ -e "$data/$path" ] || [ -L "$data/$path" ] ||
            { /bin/cp -Rp "$template/$path" "$data/$path" && printf 'project-links: added %s\n' "${path#.}"; }
    done
    while IFS="$tab" read -r source target; do
        [ -n "$target" ] && [ ! -e "$data/$target" ] && /bin/mkdir -p "$data/$target" && printf 'project-links: added /%s\n' "$target"
    done < /usr/share/firmlinks
    printf '%s\n' "$build" > "$stamp.new" && /bin/mv -f "$stamp.new" "$stamp"
fi
# The list's labels without its comments; gui/ ones apply to every account's session.
listed=" $(/usr/bin/sed -e 's/#.*//' "$jobs" | /usr/bin/tr -s '[:space:]' ' ') "
uids=
for home in /Users/*; do
    uid=$(/usr/bin/stat -f %u "$home" 2>/dev/null) && [ "$uid" -ge 501 ] && uids="$uids $uid"
done
targets() {
    case $1 in
    gui/*) for uid in $uids; do printf 'gui/%s/%s\n' "$uid" "${1#gui/}"; done ;;
    *) printf 'system/%s\n' "$1" ;;
    esac
}
# An account's session reads its overrides from disabled.<uid>.plist when launchd creates the session, and launchctl can only
# change the overrides of a session that exists. So a gui/ entry is written into that file (as a new install's seed writes
# it), and given to launchd as well when the session is already up.
db=/private/var/db/com.apple.xpc.launchd
override() {
    target=$1 state=$2 domain=${1%/*} label=${1##*/}
    case $(/bin/launchctl print-disabled "$domain" 2>/dev/null) in
    *"\"$label\" => $state"*) return 1 ;;
    esac
    case $domain in
    gui/*)
        file=$db/disabled.${domain#gui/}.plist
        value=true; [ "$state" = disabled ] || value=false
        case $(/usr/libexec/PlistBuddy -c "Print :$label" "$file" 2>/dev/null) in
        "$value") /bin/launchctl print "$domain" >/dev/null 2>&1 || return 1 ;;
        true | false) /usr/libexec/PlistBuddy -c "Set :$label $value" "$file" ;;
        *) /usr/libexec/PlistBuddy -c "Add :$label bool $value" "$file" >/dev/null ;;
        esac
        /bin/launchctl print "$domain" >/dev/null 2>&1 || return 0
        ;;
    esac
    /bin/launchctl "${state%d}" "$target"
}
# Only jobs that this list disabled: launchd's overrides also hold the user's choices (Remote Login, Screen Sharing, ...).
[ -f "$applied" ] && for job in $(/bin/cat "$applied"); do
    case $listed in *" $job "*) continue ;; esac
    for target in $(targets "$job"); do
        override "$target" enabled && printf 'project-links: enabled %s\n' "$target"
    done
done
for job in $listed; do
    for target in $(targets "$job"); do
        override "$target" disabled && printf 'project-links: disabled %s\n' "$target"
        # A running one goes at the next boot: stopping watchdogd panics the kernel.
        state=$(/bin/launchctl print "$target" 2>/dev/null) || continue
        case $state in
        *"state = running"*) ;;
        *) /bin/launchctl bootout "$target" && printf 'project-links: removed %s\n' "$target" ;;
        esac
    done
done
echo $listed > "$applied.new" && /bin/mv -f "$applied.new" "$applied"
# Installers up to 0.14.1 kept the account they created (UID 501) out of SecureToken. Without one, a password dialog that checks
# through LocalAuthentication (Open Anyway, Find My Mac) refuses the right password. Once the mark is gone, opendirectoryd gives
# an administrator the system's first token at its next authentication; when another account has one, that account has to.
mark=';DisabledTags;SecureToken'
user=$(/usr/bin/dscl . -search /Users UniqueID 501 2>/dev/null | /usr/bin/sed -n '1s/[[:space:]].*//p')
[ -n "$user" ] && /usr/bin/dscl . -read "/Users/$user" AuthenticationAuthority 2>/dev/null | /usr/bin/grep -qF "$mark" &&
    /usr/bin/dscl . -delete "/Users/$user" AuthenticationAuthority "$mark" &&
    echo 'project-links: the account from the installation can have a SecureToken'
bt=/Library/Preferences/com.apple.MobileBluetooth.debug
/usr/bin/defaults read "$bt" GATT 2>/dev/null | /usr/bin/grep -q 'MTU = 512;' ||
    { /usr/bin/defaults write "$bt" GATT -dict-add MTU -int 512 && printf 'project-links: %s GATT MTU 512\n' "$bt"; }
ss=/Library/Preferences/com.apple.ScreenSharingServer
/usr/bin/defaults read "$ss" hostSettings 2>/dev/null | /usr/bin/grep -q 'preventHighPerformanceConnections = 1;' ||
    { /usr/bin/defaults write "$ss" hostSettings -dict-add preventHighPerformanceConnections -bool true &&
        printf 'project-links: %s preventHighPerformanceConnections\n' "$ss"; }
airplay=/Library/Preferences/com.apple.airplay
[ "$(/usr/bin/defaults read "$airplay" senderSupports4k60444 2>/dev/null)" = 0 ] ||
    { /usr/bin/defaults write "$airplay" senderSupports4k60444 -int 0 && printf 'project-links: %s senderSupports4k60444\n' "$airplay"; }
[ "$(/usr/bin/defaults read "$airplay" AVConferenceBasedScreenMirroring 2>/dev/null)" = 0 ] ||
    { /usr/bin/defaults write "$airplay" AVConferenceBasedScreenMirroring -int 0 &&
        printf 'project-links: %s AVConferenceBasedScreenMirroring\n' "$airplay"; }
coremedia=/Library/Preferences/com.apple.coremedia
[ "$(/usr/bin/defaults read "$coremedia" wirelessdisplay_encoder_codec_type 2>/dev/null)" = avc1 ] ||
    { /usr/bin/defaults write "$coremedia" wirelessdisplay_encoder_codec_type -string avc1 &&
        printf 'project-links: %s wirelessdisplay_encoder_codec_type\n' "$coremedia"; }
# BlueTool takes a UART controller for one with a serial flash to update: it does not know this one, fails, and bluetoothd starts
# over. This is Apple's own switch for that step; the controller's firmware is the driver's to load.
skip=/private/etc/bluetool/SkipBluetoothAutomaticFirmwareUpdate
[ -e "$skip" ] || { /bin/mkdir -p "${skip%/*}" && : > "$skip" && printf 'project-links: %s\n' "$skip"; }
# Setup Assistant shows its pages again to a new account and after a change of macOS, and the one for the Apple Account does not
# let go while the tablet is online. It skips them if this file names them; macOS empties the folder at every start, but for a
# file with this flag.
pages='/Library/Managed Preferences/com.apple.SetupAssistant.managed.plist'
[ ! -e /private/var/db/.AppleSetupDone ] || [ -e "$pages" ] ||
    { /bin/mkdir -p "${pages%/*}" && printf '%s\n' '<plist version="1.0"><dict><key>SkipSetupItems</key><array><string>All</string></array></dict></plist>' > "$pages" &&
        /usr/bin/chflags uchg "$pages" && printf 'project-links: %s\n' "$pages"; }
airdrop=/Library/Preferences/com.apple.Sharing
/usr/bin/defaults read "$airdrop" PINPairingAirDrop >/dev/null 2>&1 ||
    { /usr/bin/defaults write "$airdrop" PINPairingAirDrop -bool false && printf 'project-links: %s PINPairingAirDrop\n' "$airdrop"; }
