#!/bin/sh
# Stage an approved Mapster payload supplied by the authenticated host.
# Activation and runtime verification are separate lifecycle operations.
set -eu
umask 077
[ "$#" -eq 1 ]
payload=$1
root=/opt/ascent
runtime=/usrdata/ascent/runtime
state=/usrdata/ascent/widget_state
boot=/etc/init.d/S99zascent
manifest=$root/ascent.manifest
marker=$state/mapster.unloaded
lock=$root/.mapster-unload-lock

prepare_directory() {
    if [ ! -e "$1" ] && [ ! -L "$1" ]; then
        prepare_directory "$(dirname "$1")"
        mkdir "$1"
    fi
    [ -d "$1" ] && [ ! -L "$1" ] && [ "$(readlink -f "$1")" = "$1" ]
}
digest_matches() {
    [ -f "$1" ] && [ ! -L "$1" ] || return 1
    hash=$(sha256sum "$1") || return 1
    [ "${hash%% *}" = "$2" ]
}

# Validate all supplied bytes before creating receiver directories.
table='ascent_map_engine|bin/ascent_map_engine|1c3feb0d3549928e8f5e47b29665b09fc136354da9081cb245d4c7798081ac4d
ascent_runtime_bridge|bin/ascent_runtime_bridge|489d3c5785cc15b7db75e9f3bea196b2e3ed043e73cd1c34840d27486a126e3d
libascent_frame_overlay.so|bin/libascent_frame_overlay.so|b9a0ee64bd7213f94b9f366a2754a0c184fee8e1704d4930fa7e931931306128
ascent-start.sh|ascent-start.sh|ebf36e97c09b1ac0ef8aff57b25b4adea03b33b2a5baec81686da87cfe89535c
ascent_runtime_bridge|@bridge|489d3c5785cc15b7db75e9f3bea196b2e3ed043e73cd1c34840d27486a126e3d
S99zascent|@boot|8ce5712663ea3f239bbe6345eaef967f237e6a66434f34affcfaf7e7ad4f2a49'
while IFS='|' read -r member relative digest; do
    digest_matches "$payload/$member" "$digest"
done <<EOF
$table
EOF

for dir in "$root" "$root/bin" "$root/maps" "$root/var" "$runtime" "$state" "$(dirname "$boot")"; do
    prepare_directory "$dir"
done
mkdir "$lock"
installed=
temporary=
committed=no
cleanup() {
    result=$?
    trap - 0 HUP INT TERM
    set +e
    if [ "$committed" = no ]; then
        for file in $installed; do rm -f "$file" || result=74; done
    fi
    if [ -n "$temporary" ]; then rm -f "$temporary" || result=74; fi
    rm -f "$lock/manifest" || result=74
    rmdir "$lock" || result=74
    exit "$result"
}
trap cleanup 0
trap 'exit 73' HUP INT TERM

[ ! -L "$manifest" ]
[ ! -L "$marker" ]
if [ -e "$marker" ]; then [ -f "$marker" ]; fi
if [ -e "$manifest" ]; then
    [ -f "$manifest" ]
    awk 'NF != 2 || length($1) != 64 || $1 !~ /^[0-9a-f]+$/ ||
         $2 !~ /^(bin\/[A-Za-z0-9_.-]+|ascent-start.sh)$/ || seen[$2]++ {exit 1}' "$manifest"
    while read -r digest relative; do digest_matches "$root/$relative" "$digest"; done < "$manifest"
    awk '{print $1 "  " $2}' "$manifest" > "$lock/manifest"
else
    : > "$lock/manifest"
fi

destination() {
    case "$1" in
        @bridge) printf '%s\n' "$runtime/ascent_runtime_bridge" ;;
        @boot) printf '%s\n' "$boot" ;;
        *) printf '%s\n' "$root/$1" ;;
    esac
}
while IFS='|' read -r member relative digest; do
    file=$(destination "$relative")
    if [ -e "$file" ] || [ -L "$file" ]; then digest_matches "$file" "$digest"; fi
done <<EOF
$table
EOF

# A first install must remain inactive until the host verifies the runtime
# separately. Preserve the marker and runtime state of an existing install.
if [ ! -e "$root/bin/ascent_map_engine" ] && [ ! -e "$marker" ]; then
    (set -C; : > "$marker")
    installed="$installed $marker"
fi
while IFS='|' read -r member relative digest; do
    file=$(destination "$relative")
    if [ ! -e "$file" ]; then
        temporary=$(mktemp "$file.stage.XXXXXX")
        cp "$payload/$member" "$temporary"
        chmod 755 "$temporary"
        digest_matches "$temporary" "$digest"
        # Publish on the destination filesystem without replacing another file.
        ln "$temporary" "$file"
        installed="$installed $file"
        rm "$temporary"
        temporary=
    fi
    digest_matches "$file" "$digest"
    case "$relative" in
        @*) ;;
        *) grep -Fqx "$digest  $relative" "$lock/manifest" ||
           printf '%s  %s\n' "$digest" "$relative" >> "$lock/manifest" ;;
    esac
done <<EOF
$table
EOF

(cd "$root" && sha256sum -c "$lock/manifest" >/dev/null)
mv "$lock/manifest" "$manifest"
committed=yes
echo MAPSTER_FILES_VERIFIED
