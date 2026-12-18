#!/usr/bin/env bash
set -euo pipefail

server_binary=${1:?server binary path is required}
python=${2:?Python interpreter path is required}
curl=${3:?curl path is required}
work=$(mktemp -d)
server_pid=

cleanup() {
    if [[ -n "$server_pid" ]]; then
        kill "$server_pid" 2>/dev/null || true
        wait "$server_pid" 2>/dev/null || true
    fi
    rm -rf "$work"
}
trap cleanup EXIT

port=$("$python" -c \
    'import socket; s=socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1]); s.close()')
data_dir="$work/data"
mkdir -p "$data_dir/etc"

"$python" - "$data_dir" "$port" <<'PY'
import hashlib
import json
import os
import pathlib
import sys

root = pathlib.Path(sys.argv[1])
port = int(sys.argv[2])
salt = "00112233445566778899aabbccddeeff"
password = "dms-e2e-password"
password_hash = hashlib.pbkdf2_hmac(
    "sha256", password.encode(), bytes.fromhex(salt), 600000
).hex()
config = {
    "root": str(root),
    "listen_address": "127.0.0.1",
    "port": port,
    "refresh_token": "a" * 64,
    "users": [{
        "user": "qa",
        "pass_salt": salt,
        "pass_hash": password_hash,
        "groups": ["qa"],
        "admin": True,
    }, {
        "user": "alice",
        "pass_salt": salt,
        "pass_hash": password_hash,
        "groups": ["qa"],
        "admin": False,
    }],
}
(root / "etc" / "config.json").write_text(json.dumps(config), encoding="utf-8")
os.chmod(root / "etc" / "config.json", 0o600)
(root / "etc" / "permissions.csv").write_text(
    "路径,对象(部门/用户),读,写,删,手动增版,手动删版,保存策略,上传,重命名/移动\n"
    "/,@all,0,0,0,0,0,0,0,0\n"
    "/,qa,1,1,1,0,0,0,1,1\n"
    "/,alice,1,0,0,0,0,0,0,0\n"
    "/new/,qa,1,1,1,0,0,1,1,1\n",
    encoding="utf-8",
)
(root / "etc" / "upload-allowlist.txt").write_text("dwg\n", encoding="utf-8")
(root / "etc" / "upload-denylist.txt").write_text("", encoding="utf-8")
(root / "admin").mkdir()
(root / "admin" / "pending_delete.csv").write_text("", encoding="utf-8")
(root / "filestore").mkdir()
(root / "filestore" / "bootstrap.dwg").write_bytes(b"existing file\n")
(root / "etc" / "file_metadata.json").write_text(
    json.dumps({"/bootstrap.dwg": {"owner": "bootstrap", "created_at": "test"}}),
    encoding="utf-8",
)
(root / "payload.dwg").write_bytes(b"dms end-to-end payload\n")
(root / "overwrite.dwg").write_bytes(b"overwritten current revision\n")
(root / "create-new.dwg").write_bytes(b"new revision content\n")
PY

"$server_binary" --config "$data_dir/etc/config.json" >"$work/server.log" 2>&1 &
server_pid=$!
base_url="http://127.0.0.1:$port"

ready=false
for _ in $(seq 1 50); do
    if "$curl" --silent --show-error --max-time 1 \
        --output /dev/null "$base_url/api/upload-policy" 2>/dev/null; then
        ready=true
        break
    fi
    sleep 0.1
done
if [[ "$ready" != true ]]; then
    cat "$work/server.log" >&2
    echo "DMS server did not become ready" >&2
    exit 1
fi

login_response=$("$curl" --fail --silent --show-error \
    -H 'Content-Type: application/json' \
    --data '{"user":"qa","pass":"dms-e2e-password"}' \
    "$base_url/api/login")
token=$("$python" -c \
    'import json,sys; print(json.load(sys.stdin)["token"])' <<<"$login_response")
auth_header="Authorization: Bearer $token"

short_password_status=$("$curl" --silent --output /dev/null \
    --write-out '%{http_code}' -X POST \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"username":"short-password-test","password":"12345678","groups":[],"admin":false}' \
    "$base_url/api/admin/users")
[[ "$short_password_status" == 400 ]] || {
    echo "An eight-byte password returned HTTP $short_password_status" >&2
    exit 1
}

sql_payloads=(
    "' OR 1=1 --"
    '"; DROP TABLE users; --'
    "single' and \"double\" quotes"
    'back\slash'
    '组-雪-é'
)
for index in "${!sql_payloads[@]}"; do
    payload=${sql_payloads[$index]}
    group_name="payload-group-${index}-${payload}"
    user_name="payload-user-${index}-${payload}"
    renamed_group="renamed-group-${index}-${payload}"
    renamed_user="renamed-user-${index}-${payload}"

    group_body=$("$python" -c \
        'import json,sys; print(json.dumps({"name":sys.argv[1]}, ensure_ascii=False))' \
        "$group_name")
    group_response=$("$curl" --fail --silent --show-error -X POST \
        -H "$auth_header" -H 'Content-Type: application/json' \
        --data "$group_body" "$base_url/api/admin/groups")
    payload_group_id=$("$python" -c \
        'import json,sys; print(json.load(sys.stdin)["id"])' \
        <<<"$group_response")

    user_body=$("$python" -c \
        'import json,sys; print(json.dumps({"username":sys.argv[1],"password":"123456789","groups":[sys.argv[2]],"admin":False}, ensure_ascii=False))' \
        "$user_name" "$group_name")
    user_response=$("$curl" --fail --silent --show-error -X POST \
        -H "$auth_header" -H 'Content-Type: application/json' \
        --data "$user_body" "$base_url/api/admin/users")
    payload_user_id=$("$python" -c \
        'import json,sys; print(json.load(sys.stdin)["id"])' \
        <<<"$user_response")

    renamed_group_body=$("$python" -c \
        'import json,sys; print(json.dumps({"name":sys.argv[1]}, ensure_ascii=False))' \
        "$renamed_group")
    "$curl" --fail --silent --show-error -X PUT \
        -H "$auth_header" -H 'Content-Type: application/json' \
        --data "$renamed_group_body" \
        "$base_url/api/admin/groups/$payload_group_id" >/dev/null
    renamed_user_body=$("$python" -c \
        'import json,sys; print(json.dumps({"username":sys.argv[1],"groups":[sys.argv[2]],"admin":False,"enabled":True}, ensure_ascii=False))' \
        "$renamed_user" "$renamed_group")
    "$curl" --fail --silent --show-error -X PUT \
        -H "$auth_header" -H 'Content-Type: application/json' \
        --data "$renamed_user_body" \
        "$base_url/api/admin/users/$payload_user_id" >/dev/null

    payload_users=$("$curl" --fail --silent --show-error \
        -H "$auth_header" "$base_url/api/admin/users")
    "$python" -c \
        'import json,sys; users=json.loads(sys.argv[3])["users"]; user=next(u for u in users if u["username"]==sys.argv[1]); assert user["groups"]==[sys.argv[2]] and any(u["username"]=="qa" for u in users)' \
        "$renamed_user" "$renamed_group" "$payload_users"

    payload_login_body=$("$python" -c \
        'import json,sys; print(json.dumps({"user":sys.argv[1],"pass":"123456789"}, ensure_ascii=False))' \
        "$renamed_user")
    payload_login=$("$curl" --fail --silent --show-error \
        -H 'Content-Type: application/json' --data "$payload_login_body" \
        "$base_url/api/login")
    "$python" -c \
        'import json,sys; result=json.loads(sys.argv[2]); assert result["user"]==sys.argv[1] and not result["is_admin"]' \
        "$renamed_user" "$payload_login"
    "$curl" --fail --silent --show-error -X DELETE \
        -H "$auth_header" \
        "$base_url/api/admin/users/$payload_user_id" >/dev/null
    "$curl" --fail --silent --show-error -X DELETE \
        -H "$auth_header" \
        "$base_url/api/admin/groups/$payload_group_id" >/dev/null
done

admin_users=$("$curl" --fail --silent --show-error \
    -H "$auth_header" "$base_url/api/admin/users")
"$python" -c \
    'import json,sys; users=json.load(sys.stdin)["users"]; assert len(users)==2 and any(u["username"]=="qa" and u["admin"] for u in users) and all("password_hash" not in u for u in users)' \
    <<<"$admin_users"
groups=$("$curl" --fail --silent --show-error \
    -H "$auth_header" "$base_url/api/admin/groups")
"$python" -c \
    'import json,sys; assert "qa" in json.load(sys.stdin)["groups"]' \
    <<<"$groups"

created_group=$("$curl" --fail --silent --show-error \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"name":"engineering"}' \
    "$base_url/api/admin/groups")
engineering_group_id=$("$python" -c \
    'import json,sys; print(json.load(sys.stdin)["id"])' <<<"$created_group")

created=$("$curl" --fail --silent --show-error \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"username":"newuser","password":"initial-strong-password","groups":["engineering"],"admin":false}' \
    "$base_url/api/admin/users")
new_user_id=$("$python" -c \
    'import json,sys; print(json.load(sys.stdin)["id"])' <<<"$created")
non_admin_login=$("$curl" --fail --silent --show-error \
    -H 'Content-Type: application/json' \
    --data '{"user":"newuser","pass":"initial-strong-password"}' \
    "$base_url/api/login")
non_admin_token=$("$python" -c \
    'import json,sys; r=json.load(sys.stdin); assert not r["is_admin"]; print(r["token"])' \
    <<<"$non_admin_login")
admin_status=$("$curl" --silent --output /dev/null --write-out '%{http_code}' \
    -H "Authorization: Bearer $non_admin_token" \
    "$base_url/api/admin/users")
[[ "$admin_status" == 403 ]] || {
    echo "Non-admin user management request returned HTTP $admin_status" >&2
    exit 1
}
non_admin_permissions_status=$("$curl" --silent --output /dev/null \
    --write-out '%{http_code}' -H "Authorization: Bearer $non_admin_token" \
    "$base_url/api/admin/permissions")
[[ "$non_admin_permissions_status" == 403 ]] || {
    echo "Non-admin permission management request returned HTTP $non_admin_permissions_status" >&2
    exit 1
}

"$python" - "$data_dir/etc/permissions.csv" <<'PY'
import pathlib
import sys

path = pathlib.Path(sys.argv[1])
with path.open("a", encoding="utf-8") as permissions:
    permissions.write("/new/,engineering,1,0,0,0,0,0,0,0\n")
PY
"$curl" --fail --silent --show-error -X POST \
    -H "X-DMS-Refresh-Token: aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" \
    "$base_url/api/internal/refresh" >/dev/null
managed_groups=$("$curl" --fail --silent --show-error \
    -H "$auth_header" "$base_url/api/admin/group-management")
"$python" -c \
    'import json,sys; g=next(g for g in json.load(sys.stdin)["groups"] if g["name"]=="engineering"); assert g["member_count"]==1 and g["has_acl"]' \
    <<<"$managed_groups"
"$curl" --fail --silent --show-error -X PUT \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"name":"engineering-renamed"}' \
    "$base_url/api/admin/groups/$engineering_group_id" >/dev/null
grep -q '^/new/,engineering-renamed,1,0,0,0,0,0,0,0$' \
    "$data_dir/etc/permissions.csv"
updated_users=$("$curl" --fail --silent --show-error \
    -H "$auth_header" "$base_url/api/admin/users")
"$python" -c \
    'import json,sys; u=next(u for u in json.load(sys.stdin)["users"] if u["username"]=="newuser"); assert u["groups"]==["engineering-renamed"]' \
    <<<"$updated_users"
used_group_delete_status=$("$curl" --silent --output /dev/null \
    --write-out '%{http_code}' -X DELETE -H "$auth_header" \
    "$base_url/api/admin/groups/$engineering_group_id")
[[ "$used_group_delete_status" == 409 ]] || {
    echo "Deleting a group with members or ACL returned HTTP $used_group_delete_status" >&2
    exit 1
}

permission_snapshot=$("$curl" --fail --silent --show-error \
    -H "$auth_header" "$base_url/api/admin/permissions")
permission_update=$("$python" - "$permission_snapshot" <<'PY'
import json
import sys

snapshot = json.loads(sys.argv[1])
assert snapshot["rules"] and len(snapshot["revision"]) == 64
snapshot["rules"] = [
    rule for rule in snapshot["rules"]
    if rule["object"] != "engineering-renamed"
]
print(json.dumps({
    "revision": snapshot["revision"],
    "rules": snapshot["rules"],
}, separators=(",", ":")))
PY
)
"$curl" --fail --silent --show-error -X PUT \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data "$permission_update" \
    "$base_url/api/admin/permissions" >/dev/null
stale_permission_status=$("$curl" --silent --output /dev/null \
    --write-out '%{http_code}' -X PUT -H "$auth_header" \
    -H 'Content-Type: application/json' --data "$permission_update" \
    "$base_url/api/admin/permissions")
[[ "$stale_permission_status" == 409 ]] || {
    echo "Stale permission update returned HTTP $stale_permission_status" >&2
    exit 1
}
"$curl" --fail --silent --show-error -X PUT \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"username":"newuser","groups":[],"admin":false,"enabled":true}' \
    "$base_url/api/admin/users/$new_user_id" >/dev/null
"$curl" --fail --silent --show-error -X DELETE \
    -H "$auth_header" "$base_url/api/admin/groups/$engineering_group_id" \
    >/dev/null

alice_id=$("$python" -c \
    'import json,sys; print(next(u["id"] for u in json.load(sys.stdin)["users"] if u["username"]=="alice"))' \
    <<<"$admin_users")
"$curl" --fail --silent --show-error -X PUT \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"username":"renamed-alice","groups":["qa"],"admin":false,"enabled":true}' \
    "$base_url/api/admin/users/$alice_id" >/dev/null
grep -q '^/,renamed-alice,1,0,0,0,0,0,0,0$' \
    "$data_dir/etc/permissions.csv"
renamed_login=$("$curl" --fail --silent --show-error \
    -H 'Content-Type: application/json' \
    --data '{"user":"renamed-alice","pass":"dms-e2e-password"}' \
    "$base_url/api/login")
renamed_token=$("$python" -c \
    'import json,sys; print(json.load(sys.stdin)["token"])' <<<"$renamed_login")
"$curl" --fail --silent --show-error \
    -H "Authorization: Bearer $renamed_token" \
    "$base_url/api/list?path=%2F" >/dev/null

"$curl" --fail --silent --show-error -X POST \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"password":"reset-strong-password"}' \
    "$base_url/api/admin/users/$alice_id/password" >/dev/null
old_password_status=$("$curl" --silent --output /dev/null --write-out '%{http_code}' \
    -H "Authorization: Bearer $renamed_token" \
    "$base_url/api/upload-policy")
[[ "$old_password_status" == 401 ]] || {
    echo "Password reset did not revoke the previous session" >&2
    exit 1
}
new_password_login=$("$curl" --fail --silent --show-error \
    -H 'Content-Type: application/json' \
    --data '{"user":"renamed-alice","pass":"reset-strong-password"}' \
    "$base_url/api/login")
new_password_token=$("$python" -c \
    'import json,sys; print(json.load(sys.stdin)["token"])' <<<"$new_password_login")

"$curl" --fail --silent --show-error -X PUT \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"username":"renamed-alice","groups":["qa"],"admin":false,"enabled":false}' \
    "$base_url/api/admin/users/$alice_id" >/dev/null
disabled_status=$("$curl" --silent --output /dev/null --write-out '%{http_code}' \
    -H "Authorization: Bearer $new_password_token" \
    "$base_url/api/upload-policy")
[[ "$disabled_status" == 401 ]] || {
    echo "Disabling an account did not revoke the existing session" >&2
    exit 1
}
"$curl" --fail --silent --show-error -X PUT \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"username":"renamed-alice","groups":["qa"],"admin":false,"enabled":true}' \
    "$base_url/api/admin/users/$alice_id" >/dev/null

"$curl" --fail --silent --show-error -X DELETE \
    -H "$auth_header" "$base_url/api/admin/users/$alice_id" >/dev/null
if grep -q '^/,renamed-alice,' "$data_dir/etc/permissions.csv"; then
    echo "Deleting an account left its ACL subject behind" >&2
    exit 1
fi
"$curl" --fail --silent --show-error -X DELETE \
    -H "$auth_header" "$base_url/api/admin/users/$new_user_id" >/dev/null

list_response=$("$curl" --fail --silent --show-error \
    -H "$auth_header" "$base_url/api/list?path=%2F")
"$python" -c \
    'import json,sys; n=json.load(sys.stdin)["nodes"]; assert len(n) == 1 and n[0]["name"] == "bootstrap.dwg" and n[0]["owner"] == "bootstrap"' \
    <<<"$list_response"

"$curl" --fail --silent --show-error \
    -H "$auth_header" \
    --data-binary "@$data_dir/payload.dwg" \
    "$base_url/api/upload?path=%2F&name=sample.dwg" >/dev/null
list_response=$("$curl" --fail --silent --show-error \
    -H "$auth_header" "$base_url/api/list?path=%2F")
"$python" -c \
    'import json,sys; n=next(n for n in json.load(sys.stdin)["nodes"] if n["name"] == "sample.dwg"); assert n["save_mode"] == 0 and n["owner"] == "qa"' \
    <<<"$list_response"

open_response=$("$curl" --fail --silent --show-error \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"path":"/sample.dwg"}' "$base_url/api/file/open")
"$python" -c \
    'import json,sys; r=json.load(sys.stdin); assert r["status"] == "editable" and r["version"] == 1' \
    <<<"$open_response"
"$curl" --fail --silent --show-error -X PUT \
    -H "$auth_header" -H 'If-Match: "rev_1"' \
    --data-binary "@$data_dir/overwrite.dwg" \
    "$base_url/api/file?path=%2Fsample.dwg" |
    "$python" -c \
        'import json,sys; assert json.load(sys.stdin)["version"] == 1'
versions=$("$curl" --fail --silent --show-error \
    -H "$auth_header" "$base_url/api/file/versions?path=%2Fsample.dwg")
"$python" -c \
    'import json,sys; assert [v["rev"] for v in json.load(sys.stdin)["versions"]] == [1]' \
    <<<"$versions"
"$curl" --fail --silent --show-error \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"path":"/sample.dwg"}' "$base_url/api/file/close" >/dev/null

"$curl" --fail --silent --show-error \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"path":"/new"}' "$base_url/api/mkdir" >/dev/null
"$curl" --fail --silent --show-error \
    -H "$auth_header" \
    --data-binary "@$data_dir/payload.dwg" \
    "$base_url/api/upload?path=%2Fnew&name=sample.dwg" >/dev/null
list_response=$("$curl" --fail --silent --show-error \
    -H "$auth_header" "$base_url/api/list?path=%2Fnew")
"$python" -c \
    'import json,sys; r=json.load(sys.stdin); assert r["directory_save_mode"] == 1 and r["nodes"][0]["save_mode"] == 1' \
    <<<"$list_response"
open_response=$("$curl" --fail --silent --show-error \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"path":"/new/sample.dwg"}' "$base_url/api/file/open")
"$python" -c \
    'import json,sys; r=json.load(sys.stdin); assert r["status"] == "editable" and r["version"] == 1' \
    <<<"$open_response"
"$curl" --fail --silent --show-error -X PUT \
    -H "$auth_header" -H 'If-Match: "rev_1"' \
    --data-binary "@$data_dir/create-new.dwg" \
    "$base_url/api/file?path=%2Fnew%2Fsample.dwg" |
    "$python" -c \
        'import json,sys; assert json.load(sys.stdin)["version"] == 2'
versions=$("$curl" --fail --silent --show-error \
    -H "$auth_header" "$base_url/api/file/versions?path=%2Fnew%2Fsample.dwg")
"$python" -c \
    'import json,sys; assert [v["rev"] for v in json.load(sys.stdin)["versions"]] == [1, 2]' \
    <<<"$versions"
"$curl" --fail --silent --show-error \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"path":"/new/sample.dwg"}' "$base_url/api/file/close" >/dev/null

"$curl" --fail --silent --show-error \
    -H "$auth_header" -H 'Content-Type: application/json' \
    --data '{"from":"/sample.dwg","to":"/renamed.dwg"}' \
    "$base_url/api/rename" >/dev/null
list_response=$("$curl" --fail --silent --show-error \
    -H "$auth_header" "$base_url/api/list?path=%2F")
"$python" - "$data_dir/etc/file_metadata.json" <<'PY'
import json
import pathlib
import sys

metadata = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
assert "/sample.dwg" not in metadata and metadata["/renamed.dwg"]["owner"] == "qa"
PY
"$python" -c \
    'import json,sys; n=next(n for n in json.load(sys.stdin)["nodes"] if n["name"] == "renamed.dwg"); assert n["owner"] == "qa"' \
    <<<"$list_response"

"$curl" --fail --silent --show-error -X DELETE \
    -H "$auth_header" "$base_url/api/file?path=%2Frenamed.dwg" >/dev/null
if [[ -e "$data_dir/filestore/renamed.dwg" ]]; then
    echo "E2E delete did not remove the renamed file" >&2
    exit 1
fi
"$python" - "$data_dir/etc/file_metadata.json" <<'PY'
import json
import pathlib
import sys

metadata = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding="utf-8"))
assert "/renamed.dwg" not in metadata and metadata["/bootstrap.dwg"]["owner"] == "bootstrap"
PY

echo "DMS authentication, account management, file API E2E passed"
