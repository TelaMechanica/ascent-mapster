#!/bin/sh
# Promote a known installed MAX engine and launcher. The next launch uses the new pair.
set -eu
umask 077
root=/opt/ascent
journal=$root/.mapster-recovery-1.2.3
lock=$root/.mapster-unload-lock
manifest=$root/ascent.manifest
old_engine=1c3feb0d3549928e8f5e47b29665b09fc136354da9081cb245d4c7798081ac4d
new_engine=76a5fec073f3c29433221e1209ada71008f2149fc49075f3d2c7c9f3a629732e
old_start=ebf36e97c09b1ac0ef8aff57b25b4adea03b33b2a5baec81686da87cfe89535c
new_start=d1871b331cfe562385e6c374b132885fddc12204ba17a37a0b4033b7dd72ed65
mode=${1:?apply or rollback}
payload=${2:?verified package directory}
boot=${3:?selected kernel boot ID}
case "$mode" in apply|rollback) ;; *) exit 2 ;; esac
regular() { [ -f "$1" ] && [ ! -L "$1" ]; }
digest() { sha256sum "$1" | cut -d' ' -f1; }
matches() { regular "$1" && [ "$(digest "$1")" = "$2" ]; }
check_boot() { [ "$(cat /proc/sys/kernel/random/boot_id)" = "$boot" ]; }
check_boot
set -- $(pidof ar_ldy_gnd)
[ "$#" = 1 ] || exit 1
[ "$(digest "/proc/$1/exe")" = 3168957c0e259f4fe6ccc68c0752bef431c4a5e79e123252966bf0014ba71db0 ]
matches /etc/init.d/S99zascent 8ce5712663ea3f239bbe6345eaef967f237e6a66434f34affcfaf7e7ad4f2a49
for dir in "$root" "$root/bin"; do [ "$(readlink -f "$dir")" = "$dir" ] && [ -d "$dir" ] || exit 1; done
if [ "$mode" = apply ]; then
    matches "$payload/ascent_map_engine" "$new_engine"
    matches "$payload/ascent-start.sh" "$new_start"
fi
if [ ! -d "$journal" ]; then [ "$mode" = apply ] || exit 1; mkdir "$journal"; fi
[ ! -L "$journal" ] && [ "$(readlink -f "$journal")"  = "$journal" ] || exit 1
exec 9<"$journal"
flock -n 9
if ! ln -sT "$journal" "$lock" 2>/dev/null; then
    [ -L "$lock" ] && [ "$(readlink "$lock")" = "$journal" ] || { echo MAPSTER_LIFECYCLE_BUSY; exit 1; }
fi
stage=
cleanup() {
    if [ -n "$stage" ]; then rm -f "$stage"; fi
    if [ -L "$lock" ] && [ "$(readlink "$lock")" = "$journal" ]; then rm "$lock"; fi
}
trap cleanup EXIT
trap 'exit 1' HUP TERM INT
safe_manifest() {
    regular "$1" && awk 'NF!=2 || length($1)!=64 || $1!~/^[0-9a-f]+$/ ||
        $2!~/^(bin\/[a-zA-Z0-9_.-]+|ascent-start.sh)$/ || seen[$2]++ {bad=1}
        END {exit (bad || !seen["bin/ascent_map_engine"] || !seen["ascent-start.sh"])}' "$1"
}
line() { awk -v n="$2" '$2==n{print $1}' "$1"; }
publish() {
    stage=$(mktemp "$2.stage.XXXXXX")
    cp "$1" "$stage"
    chmod "$3" "$stage"
    [ "$(digest "$stage")" = "$4" ]
    mv -f "$stage" "$2"
    stage=
}
engine=$root/bin/ascent_map_engine
launcher=$root/ascent-start.sh
saved=$journal/original
safe_manifest "$manifest"
if [ ! -e "$saved" ]; then
    [ "$mode" = apply ]
    (cd "$root" && sha256sum -c -s "$manifest")
    matches "$engine" "$old_engine"
    matches "$launcher" "$old_start"
    [ "$(line "$manifest" bin/ascent_map_engine)" = "$old_engine" ]
    [ "$(line "$manifest" ascent-start.sh)" = "$old_start" ]
    publish "$engine" "$journal/engine" 0700 "$old_engine"
    publish "$launcher" "$journal/start" 0700 "$old_start"
    publish "$manifest" "$saved" 0600 "$(digest "$manifest")"
    sync
fi
matches "$journal/engine" "$old_engine"
matches "$journal/start" "$old_start"
safe_manifest "$saved"
[ "$(line "$saved" bin/ascent_map_engine)" = "$old_engine" ]
[ "$(line "$saved" ascent-start.sh)" = "$old_start" ]
stage=$(mktemp "$journal/manifest.XXXXXX")
awk -v engine="$new_engine" -v starter="$new_start" '$2=="bin/ascent_map_engine"{$1=engine} $2=="ascent-start.sh"{$1=starter} {print $1"  "$2}' "$saved" > "$stage"
new_manifest=$(digest "$stage")
mv -f "$stage" "$journal/current"
stage=
current_manifest=$(digest "$manifest")
original_manifest=$(digest "$saved")
[ "$current_manifest" = "$original_manifest" ] || [ "$current_manifest" = "$new_manifest" ]
while read -r hash name; do
    case "$name" in
        bin/ascent_map_engine) matches "$engine" "$old_engine" || matches "$engine" "$new_engine" ;;
        ascent-start.sh) matches "$launcher" "$old_start" || matches "$launcher" "$new_start" ;;
        *) matches "$root/$name" "$hash" ;;
    esac || exit 1
done < "$saved"
check_boot
if [ "$mode" = apply ]; then
    want_engine=$new_engine; want_start=$new_start; want_manifest=$new_manifest
    src_engine=$payload/ascent_map_engine; src_start=$payload/ascent-start.sh; src_manifest=$journal/current
else
    want_engine=$old_engine; want_start=$old_start; want_manifest=$original_manifest
    src_engine=$journal/engine; src_start=$journal/start; src_manifest=$saved
fi
if ! matches "$engine" "$want_engine"; then publish "$src_engine" "$engine" 0755 "$want_engine"; fi
if ! matches "$launcher" "$want_start"; then publish "$src_start" "$launcher" 0755 "$want_start"; fi
if ! matches "$manifest" "$want_manifest"; then publish "$src_manifest" "$manifest" 0644 "$want_manifest"; fi
(cd "$root" && sha256sum -c -s "$manifest")
sync
check_boot
echo MAPSTER_RUNTIME_VERIFIED
