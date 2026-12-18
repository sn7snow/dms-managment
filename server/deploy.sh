#!/usr/bin/env bash
set -euo pipefail

readonly SOURCE_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
readonly TLS_SOURCE_DIR="$(cd -- "$SOURCE_DIR/.." && pwd)/tls"
readonly INSTALL_ROOT=/opt/dms
readonly TLS_INSTALL_DIR="$INSTALL_ROOT/etc/tls"
readonly USER_NAME=dmsm
readonly GROUP_NAME=dmsm

die() {
    printf 'deploy: %s\n' "$*" >&2
    exit 1
}

if [[ ${EUID} -ne 0 ]]; then
    die "run as root, for example: sudo $0"
fi

for command_name in cmake c++ cut flock getent groupadd id install mktemp rm systemctl useradd chown chmod; do
    command -v "$command_name" >/dev/null 2>&1 ||
        die "missing command '$command_name'; install build/runtime tools first (Debian/Ubuntu: apt-get install build-essential cmake libboost-system-dev libssl-dev nlohmann-json3-dev libsqlite3-dev)"
done

[[ -d "$SOURCE_DIR" ]] ||
    die "source tree not found at $SOURCE_DIR; place the server source there first"
for unit_file in dms-server.service dms-cron.service dms-cron.timer; do
    [[ -f "$SOURCE_DIR/home目录文件/$unit_file" ]] ||
        die "systemd unit template missing: $SOURCE_DIR/home目录文件/$unit_file"
done
[[ ! -L "$INSTALL_ROOT" ]] ||
    die "$INSTALL_ROOT must not be a symbolic link"
for path in etc admin filestore version_store logs run .http-tmp bin; do
    [[ ! -L "$INSTALL_ROOT/$path" ]] ||
        die "refusing symbolic runtime directory: $INSTALL_ROOT/$path"
done
[[ ! -L "$TLS_INSTALL_DIR" ]] ||
    die "refusing symbolic TLS directory: $TLS_INSTALL_DIR"
[[ -f "$INSTALL_ROOT/etc/config.json" && ! -L "$INSTALL_ROOT/etc/config.json" ]] ||
    die "prepare $INSTALL_ROOT/etc/config.json before deploying; the script never installs or overwrites production configuration"

for filename in permissions.csv upload-allowlist.txt upload-denylist.txt; do
    [[ -f "$INSTALL_ROOT/etc/$filename" && ! -L "$INSTALL_ROOT/etc/$filename" ]] ||
        die "required policy file missing or symbolic link: $INSTALL_ROOT/etc/$filename"
done

for filename in \
    permissions-admin-backup.csv \
    .permissions-admin-backup.tmp \
    .permissions-admin-update.tmp; do
    path="$INSTALL_ROOT/etc/$filename"
    [[ ! -L "$path" ]] || die "refusing symbolic permission state file: $path"
    if [[ -e "$path" ]]; then
        [[ -f "$path" ]] ||
            die "permission state path is not a regular file: $path"
    fi
done

tls_file_count=0
for filename in server.crt server.key ca.crt; do
    tls_file="$TLS_INSTALL_DIR/$filename"
    [[ ! -L "$tls_file" ]] ||
        die "refusing symbolic TLS file: $tls_file"
    if [[ -e "$tls_file" ]]; then
        [[ -f "$tls_file" && -s "$tls_file" ]] ||
            die "TLS destination is not a non-empty regular file: $tls_file"
        ((tls_file_count += 1))
    fi
done

if ((tls_file_count == 3)); then
    tls_action=skip
elif ((tls_file_count != 0)); then
    die "incomplete TLS files in $TLS_INSTALL_DIR; refusing to mix certificates and keys"
else
    [[ ! -e "$TLS_INSTALL_DIR" || -d "$TLS_INSTALL_DIR" ]] ||
        die "TLS destination exists but is not a directory: $TLS_INSTALL_DIR"
    [[ -d "$TLS_SOURCE_DIR" && ! -L "$TLS_SOURCE_DIR" ]] ||
        die "TLS source directory is missing or unsafe: $TLS_SOURCE_DIR"
    for filename in server.crt server.key ca.crt; do
        tls_file="$TLS_SOURCE_DIR/$filename"
        [[ -f "$tls_file" && ! -L "$tls_file" && -s "$tls_file" ]] ||
            die "required TLS source file is missing or unsafe: $tls_file"
    done
    tls_action=install
fi

build_dir=$(mktemp -d "${TMPDIR:-/tmp}/dms-build.XXXXXX")
cleanup() {
    rm -rf -- "$build_dir"
}
trap cleanup EXIT

cmake -S "$SOURCE_DIR" -B "$build_dir" \
    -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$build_dir" --parallel

for unit in dms-server.service dms-cron.service dms-cron.timer; do
    if systemctl is-active --quiet "$unit"; then
        systemctl stop "$unit"
    fi
done

for path in "$INSTALL_ROOT/run/dms.pid" "$INSTALL_ROOT/admin/pending_delete.csv.lock"; do
    [[ ! -L "$path" ]] || die "refusing symbolic lock path: $path"
    if [[ -e "$path" ]] && ! flock -n "$path" true; then
        die "another DMS process is active (lock held at $path); stop the existing user service/job before deploying"
    fi
done

install -d -o root -g root -m 0755 "$INSTALL_ROOT" "$INSTALL_ROOT/run"

if ! getent group "$GROUP_NAME" >/dev/null 2>&1; then
    groupadd --system "$GROUP_NAME"
fi

if ! getent passwd "$USER_NAME" >/dev/null 2>&1; then
    if [[ -x /usr/sbin/nologin ]]; then
        nologin_shell=/usr/sbin/nologin
    elif [[ -x /sbin/nologin ]]; then
        nologin_shell=/sbin/nologin
    else
        die "cannot find a nologin shell"
    fi
    useradd --system --gid "$GROUP_NAME" --home-dir /nonexistent \
        --shell "$nologin_shell" "$USER_NAME"
else
    [[ "$(id -gn "$USER_NAME")" == "$GROUP_NAME" ]] ||
        die "existing user $USER_NAME does not have primary group $GROUP_NAME"
    [[ "$(id -nG "$USER_NAME")" == "$GROUP_NAME" ]] ||
        die "existing user $USER_NAME has unexpected supplementary groups"
    user_shell=$(getent passwd "$USER_NAME" | cut -d: -f7)
    [[ "$user_shell" == */nologin ]] ||
        die "existing user $USER_NAME has an interactive shell; review it manually before deployment"
fi

install -d -o root -g root -m 0755 "$INSTALL_ROOT/bin"
for binary in dms-server dms-cron; do
    [[ ! -L "$INSTALL_ROOT/bin/$binary" ]] ||
        die "refusing symbolic binary path: $INSTALL_ROOT/bin/$binary"
done
for path in etc admin filestore version_store logs run .http-tmp; do
    if [[ "$path" == filestore || "$path" == version_store ]]; then
        directory_mode=0750
    else
        directory_mode=0700
    fi
    install -d -o "$USER_NAME" -g "$GROUP_NAME" -m "$directory_mode" \
        "$INSTALL_ROOT/$path"
    chown -R --no-dereference "$USER_NAME:$GROUP_NAME" "$INSTALL_ROOT/$path"
done
chmod 0700 "$INSTALL_ROOT/etc"

if [[ ! -e "$INSTALL_ROOT/admin/pending_delete.csv" ]]; then
    install -o "$USER_NAME" -g "$GROUP_NAME" -m 0600 /dev/null \
        "$INSTALL_ROOT/admin/pending_delete.csv"
fi
if [[ -L "$INSTALL_ROOT/admin/pending_delete.csv" ]]; then
    die "refusing symbolic pending-delete file"
fi
chown "$USER_NAME:$GROUP_NAME" "$INSTALL_ROOT/admin/pending_delete.csv"
chmod 0600 "$INSTALL_ROOT/admin/pending_delete.csv"

for filename in config.json permissions.csv upload-allowlist.txt upload-denylist.txt; do
    chown "$USER_NAME:$GROUP_NAME" "$INSTALL_ROOT/etc/$filename"
    chmod 0600 "$INSTALL_ROOT/etc/$filename"
done

if [[ "$tls_action" == install ]]; then
    install -d -o "$USER_NAME" -g "$GROUP_NAME" -m 0700 "$TLS_INSTALL_DIR"
    install -o "$USER_NAME" -g "$GROUP_NAME" -m 0644 \
        "$TLS_SOURCE_DIR/server.crt" "$TLS_INSTALL_DIR/server.crt"
    install -o "$USER_NAME" -g "$GROUP_NAME" -m 0600 \
        "$TLS_SOURCE_DIR/server.key" "$TLS_INSTALL_DIR/server.key"
    install -o "$USER_NAME" -g "$GROUP_NAME" -m 0644 \
        "$TLS_SOURCE_DIR/ca.crt" "$TLS_INSTALL_DIR/ca.crt"
    printf 'Installed TLS runtime files from %s to %s (CA private key was not copied).\n' \
        "$TLS_SOURCE_DIR" "$TLS_INSTALL_DIR"
else
    printf 'TLS runtime files already exist in %s; skipping copy.\n' \
        "$TLS_INSTALL_DIR"
fi

for path in \
    "$INSTALL_ROOT/etc/users.sqlite" \
    "$INSTALL_ROOT/etc/users.sqlite-wal" \
    "$INSTALL_ROOT/etc/users.sqlite-shm" \
    "$INSTALL_ROOT/etc/users.sqlite-journal" \
    "$INSTALL_ROOT/etc/users.sqlite.migrated" \
    "$INSTALL_ROOT/etc/users.sqlite.migrated.tmp."* \
    "$INSTALL_ROOT/etc/permissions-admin-backup.csv" \
    "$INSTALL_ROOT/etc/.permissions-admin-backup.tmp" \
    "$INSTALL_ROOT/etc/.permissions-admin-update.tmp" \
    "$INSTALL_ROOT/etc/user-acl-transaction.json" \
    "$INSTALL_ROOT/etc/user-acl-backup-"*.csv \
    "$INSTALL_ROOT/etc/user-acl-temporary-"*.csv \
    "$INSTALL_ROOT/etc/user-acl-recovery-"*; do
    [[ -e "$path" || -L "$path" ]] || continue
    [[ ! -L "$path" ]] || die "refusing symbolic protected runtime file: $path"
    [[ -f "$path" ]] || die "protected runtime path is not a regular file: $path"
    chown "$USER_NAME:$GROUP_NAME" "$path"
    chmod 0600 "$path"
done

if [[ -e "$INSTALL_ROOT/etc/file_metadata.json" ]]; then
    [[ ! -L "$INSTALL_ROOT/etc/file_metadata.json" ]] ||
        die "refusing symbolic metadata file"
    chown "$USER_NAME:$GROUP_NAME" "$INSTALL_ROOT/etc/file_metadata.json"
    chmod 0600 "$INSTALL_ROOT/etc/file_metadata.json"
fi

cmake --install "$build_dir" --prefix "$INSTALL_ROOT"
chown root:root "$INSTALL_ROOT/bin/dms-server" "$INSTALL_ROOT/bin/dms-cron"
chmod 0755 "$INSTALL_ROOT/bin/dms-server" "$INSTALL_ROOT/bin/dms-cron"
install -o root -g root -m 0644 "$SOURCE_DIR/home目录文件/dms-server.service" \
    /etc/systemd/system/dms-server.service
install -o root -g root -m 0644 "$SOURCE_DIR/home目录文件/dms-cron.service" \
    /etc/systemd/system/dms-cron.service
install -o root -g root -m 0644 "$SOURCE_DIR/home目录文件/dms-cron.timer" \
    /etc/systemd/system/dms-cron.timer

systemctl daemon-reload
systemctl enable dms-server.service dms-cron.timer
systemctl start dms-server.service
systemctl start dms-cron.timer

printf 'DMS deployed. Verify with: systemctl status dms-server.service dms-cron.timer\n'
