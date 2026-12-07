"""Remove the reviewed MAX Mapster engine while retaining shared receiver software."""

import shlex

ROOT = '/opt/ascent'
STATE = '/usrdata/ascent/widget_state'
BOOT_HOOK = '/etc/init.d/S99zascent'
ENGINE_DIGEST = '76a5fec073f3c29433221e1209ada71008f2149fc49075f3d2c7c9f3a629732e'
STARTER_DIGEST = 'd1871b331cfe562385e6c374b132885fddc12204ba17a37a0b4033b7dd72ed65'
PREVIOUS_STARTER_DIGEST = 'ebf36e97c09b1ac0ef8aff57b25b4adea03b33b2a5baec81686da87cfe89535c'
BOOT_HOOK_DIGEST = '8ce5712663ea3f239bbe6345eaef967f237e6a66434f34affcfaf7e7ad4f2a49'


def _removal_command(*, probe=False):
    root, state, boot = map(shlex.quote, (ROOT, STATE, BOOT_HOOK))
    inventory = rf"""set -e
    umask 077
    root={root}
    state={state}
    boot={boot}
    lock="$root/.mapster-unload-lock"
    engine="$root/bin/ascent_map_engine"
    manifest="$root/ascent.manifest"
    marker="$state/mapster.unloaded"
    log="$root/var/ascent_map_engine.log"
    flag="$root/var/show_map"

    approved_file() {{
        [ -f "$1" ] && [ ! -L "$1" ] || return 1
        result=$(sha256sum "$1") || return 1
        [ "@@{{result%% *}}" = "$2" ]
    }}

    if [ -L "$root" ] || [ -L "$root/bin" ] || [ -L "$manifest" ]; then
        echo MAPSTER_OWNERSHIP_UNVERIFIED
        exit 0
    fi
    if [ ! -e "$engine" ] && [ ! -L "$engine" ]; then
        if [ -f "$manifest" ] && [ ! -L "$manifest" ] &&
           awk '$2=="bin/ascent_map_engine" {{found=1}} END {{exit !found}}' "$manifest"; then
            echo MAPSTER_OWNERSHIP_UNVERIFIED
        else echo MAPSTER_ENGINE_ABSENT
        fi
        exit 0
    fi
    if ! ([ -d "$root" ] && [ "$(readlink -f "$root")" = "$root" ] &&
          [ "$(readlink -f "$root/bin")" = "$root/bin" ] &&
          approved_file "$engine" {ENGINE_DIGEST} &&
          (approved_file "$root/ascent-start.sh" {STARTER_DIGEST} || approved_file "$root/ascent-start.sh" {PREVIOUS_STARTER_DIGEST}) &&
          approved_file "$boot" {BOOT_HOOK_DIGEST} &&
          [ -f "$manifest" ] && [ ! -L "$manifest" ] &&
          [ "$(grep -Fxc '{ENGINE_DIGEST}  bin/ascent_map_engine' "$manifest")" = 1 ] &&
          awk 'NF!=2 || length($1)!=64 || $1 !~ /^[0-9a-f]+$/ ||
               $2 !~ /^(bin\/[A-Za-z0-9_.-]+|ascent-start.sh)$/ {{exit 1}}' "$manifest" &&
          (cd "$root" && sha256sum -c ascent.manifest >/dev/null 2>&1)); then
        echo MAPSTER_OWNERSHIP_UNVERIFIED
        exit 0
    fi
    """.replace('@@', '$')
    if probe:
        return inventory + '\necho MAPSTER_ENGINE_VERIFIED'
    return inventory + rf"""
    if ! mkdir "$lock" 2>/dev/null; then
        if [ -d "$lock" ] && [ ! -L "$lock" ]; then
            echo MAPSTER_RECEIVER_LOCK_HELD
            exit 0
        fi
        exit 7
    fi
    changed=no
    marker_added=no
    finished=no
    recover() {{
        failed=$?
        set +e
        restored=yes
        if [ "$finished" = no ]; then
            if [ -f "$lock/engine" ] && [ ! -e "$engine" ] && [ ! -L "$engine" ]; then
                mv "$lock/engine" "$engine" || restored=no
            fi
            if [ -f "$lock/show_map" ]; then
                if [ ! -e "$flag" ] && [ ! -L "$flag" ]; then
                    mv "$lock/show_map" "$flag" || restored=no
                else restored=no
                fi
            fi
            if [ "$changed" = yes ]; then
                if approved_file "$engine" {ENGINE_DIGEST}; then
                    mv "$lock/original" "$manifest" || restored=no
                else restored=no
                fi
            fi
            if [ "$restored" = yes ] && [ "$marker_added" = yes ]; then rm -f "$marker"; fi
        fi
        if [ "$finished" = yes ] || [ "$restored" = yes ]; then
            if ! (rm -f "$lock/original" "$lock/remaining" && rmdir "$lock" 2>/dev/null); then
                failed=74
            fi
        fi
        exit "$failed"
    }}
    trap recover 0
    trap 'exit 73' HUP INT TERM

    state_parent=$(dirname "$state")
    test "$(readlink -f "$state_parent")" = "$state_parent"
    test ! -L "$state"
    mkdir -p "$state"
    test "$(readlink -f "$state")" = "$state"
    test ! -L "$marker"
    if [ -e "$marker" ]; then test -f "$marker"; fi
    test ! -L "$root/var"
    if [ -e "$root/var" ]; then test "$(readlink -f "$root/var")" = "$root/var"; fi
    test ! -L "$flag"
    if [ -e "$flag" ]; then test -f "$flag" && test ! -s "$flag"; fi
    test ! -L "$log"
    if [ -e "$log" ]; then test -f "$log"; fi

    owned_pids() {{
        candidates=$(pidof ascent_map_engine) || {{ [ "$?" -eq 1 ] && return 0; return 2; }}
        [ -n "$candidates" ] || return 2
        for pid in $candidates; do
            case "$pid" in *[!0-9]*) return 2;; esac
            [ "$pid" -gt 1 ] || return 2
            actual=$(readlink "/proc/$pid/exe") || {{ [ ! -d "/proc/$pid" ] && continue; return 2; }}
            if [ "$actual" = "$engine" ]; then echo "$pid"; else return 2; fi
        done
    }}

    command -v pidof >/dev/null
    pids=$(owned_pids)
    cp -p "$manifest" "$lock/original"
    awk '$2!="bin/ascent_map_engine" {{print}}' "$manifest" > "$lock/remaining"
    test -s "$lock/remaining"
    (approved_file "$root/ascent-start.sh" {STARTER_DIGEST} || approved_file "$root/ascent-start.sh" {PREVIOUS_STARTER_DIGEST})
    approved_file "$boot" {BOOT_HOOK_DIGEST}
    if [ ! -e "$marker" ]; then
        (set -C; : > "$marker")
        marker_added=yes
    fi
    for pid in $pids; do
        if [ "$(readlink "/proc/$pid/exe")" = "$engine" ]; then kill "$pid"; fi
    done
    for attempt in 1 2 3 4 5; do
        pids=$(owned_pids)
        if [ -z "$pids" ]; then break; fi
        sleep 1
    done
    test -z "$pids"

    approved_file "$engine" {ENGINE_DIGEST}
    cmp -s "$manifest" "$lock/original"
    mv "$engine" "$lock/engine"
    changed=yes
    if [ -e "$flag" ]; then mv "$flag" "$lock/show_map"; fi
    mv "$lock/remaining" "$manifest"
    (cd "$root" && sha256sum -c ascent.manifest >/dev/null 2>&1)
    test ! -e "$engine"
    test ! -L "$engine"
    test ! -e "$flag"
    test ! -L "$flag"
    test -f "$marker"
    pids=$(owned_pids)
    test -z "$pids"
    finished=yes
    rm -f "$log" "$lock/engine" "$lock/show_map"
    sync
    echo MAPSTER_ENGINE_REMOVED
    """.replace('@@', '$')


def status(session):
    reply = session.transport.run(_removal_command(probe=True), timeout=20)
    receipt = (reply.get('stdout') or '').strip()
    if reply.get('rc') == 0:
        if receipt == 'MAPSTER_ENGINE_VERIFIED':
            return {'ok': True, 'installed_version': '1.2.3', 'files_present': True}
        if receipt == 'MAPSTER_ENGINE_ABSENT':
            return {'ok': True, 'installed_version': None, 'files_present': False}
    return {'ok': False, 'error': 'MAPSTER_OWNERSHIP_UNVERIFIED'}


def unload(session):
    reply = session.transport.run(_removal_command(), timeout=35)
    receipt = (reply.get('stdout') or '').strip()
    if reply.get('rc') == 0 and receipt == 'MAPSTER_ENGINE_REMOVED':
        return {'ok': True, 'effects': 'REMOVED'}
    if reply.get('rc') == 0 and receipt in ('MAPSTER_OWNERSHIP_UNVERIFIED', 'MAPSTER_RECEIVER_LOCK_HELD'):
        return {'ok': False, 'error': receipt, 'effects': 'NONE'}
    return {'ok': False, 'error': 'MAPSTER_REMOVAL_UNCONFIRMED', 'effects': 'POSSIBLE_PARTIAL'}
