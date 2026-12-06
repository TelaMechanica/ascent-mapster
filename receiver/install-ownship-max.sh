#!/bin/sh
# Install only the reviewed, additive Mapster Ownship assets. Existing
# configuration, Mapster startup, Picker, and tap are never modified.
set -eu
umask 077
[ "$#" -eq 1 ]
payload=$1
own=/usrdata/ascent/ownship
boot=/etc/init.d/S99zmapster-ownship
lock=/usrdata/ascent/.mapster-ownship-install.lock
table='ascent_ownship|/usrdata/ascent/ownship/ascent_ownship|7fe3ef77e51a8801389f10f6be890ef4b2065b2d2cbc149978d73bd391d86f9b
supervisor.sh|/usrdata/ascent/ownship/supervisor.sh|279f488f46f58a85b9d46345452d7369fcfbe197ae4ae53330272be1ae0da504
S99zmapster-ownship|/etc/init.d/S99zmapster-ownship|1949c7390853b5f8c2433be7914e9fb9ebf06e1f8e0a97a87dfc53809605a388'
matches() {
    [ -f "$1" ] && [ ! -L "$1" ] && [ "$(sha256sum "$1" | cut -d ' ' -f1)" = "$2" ]
}
while IFS='|' read -r member target digest; do
    matches "$payload/$member" "$digest"
done <<EOF
$table
EOF
[ -d /usrdata/ascent ] && [ ! -L /usrdata/ascent ]
[ -d /etc/init.d ] && [ ! -L /etc/init.d ]
if [ ! -e "$own" ] && [ ! -L "$own" ]; then mkdir "$own"; fi
[ -d "$own" ] && [ ! -L "$own" ] && [ "$(readlink -f "$own")" = "$own" ]
mkdir "$lock"
created=
staged=
committed=no
cleanup() {
    code=$?
    trap - 0 HUP INT TERM
    set +e
    if [ "$committed" = no ]; then for item in $created; do rm -f "$item"; done; fi
    if [ -n "$staged" ]; then rm -f "$staged"; fi
    rmdir "$lock"
    exit "$code"
}
trap cleanup 0
trap 'exit 73' HUP INT TERM
while IFS='|' read -r member target digest; do
    if [ -e "$target" ] || [ -L "$target" ]; then matches "$target" "$digest"; fi
done <<EOF
$table
EOF
while IFS='|' read -r member target digest; do
    if [ ! -e "$target" ]; then
        staged=$(mktemp "$target.stage.XXXXXX")
        cp "$payload/$member" "$staged"
        chmod 755 "$staged"
        matches "$staged" "$digest"
        ln "$staged" "$target"
        created="$created $target"
        rm "$staged"
        staged=
    fi
    matches "$target" "$digest"
done <<EOF
$table
EOF
committed=yes
echo MAPSTER_OWNSHIP_FILES_VERIFIED
