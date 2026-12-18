// SPDX-License-Identifier: GPL-3.0-or-later
#include "dms/permission_provider.hpp"
#include "dms/storage.hpp"
#include "../src/server_internal.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void Require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

}  // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
                      ("dms-tests-" + dms::MakeRandomToken());
    try {
        std::filesystem::create_directories(root / "etc");
        const auto permissions_file = root / "etc" / "permissions.csv";
        {
            std::ofstream permissions(permissions_file);
            permissions << "/drawings/,@all,1,0,0,0,0,0,0\n"
                        << "/drawings/,design,1,1,0,0,0,0,1\n"
                        << "/drawings/,renamer,1,0,0,0,0,0,0,1\n"
                        << "/drawings/private/,design,1,0,0,0,0,0,0\n"
                        << "/drawings/private/,review,0,1,0,0,0,1,0\n"
                        << "/drawings/,alice,1,0,0,0,0,0,0\n";
        }
        dms::CsvPermissionProvider permissions(permissions_file);
        const auto read = permissions.Check("alice", {"design"},
                                            "/drawings/private/plan.dwg",
                                            dms::Action::READ);
        const auto write = permissions.Check("alice", {"design"},
                                             "/drawings/private/plan.dwg",
                                             dms::Action::WRITE);
        const auto multi_group_write = permissions.Check(
            "bob", {"design", "review"}, "/drawings/private/plan.dwg",
            dms::Action::WRITE);
        Require(read.allowed, "Most-specific group read grant should be allowed");
        Require(!write.allowed, "Most-specific group rule should override parent write");
        Require(multi_group_write.allowed, "Permissions from groups should be unioned");
        Require(multi_group_write.save_mode == dms::SaveMode::CREATE_NEW,
                "Writable CREATE_NEW policy should be preserved");
        const auto overwrite_policy = permissions.Check(
            "alice", {"design"}, "/drawings/plan.dwg", dms::Action::WRITE);
        Require(overwrite_policy.allowed &&
                    overwrite_policy.save_mode == dms::SaveMode::OVERWRITE_LAST,
                "Save policy 0 should overwrite the current version");
        Require(permissions.Check("alice", {"design"}, "/drawings/new.dwg",
                                  dms::Action::UPLOAD).allowed,
                "Upload permission should be independently granted");
        Require(!permissions.Check("alice", {"design"}, "/drawings/private/new.dwg",
                                   dms::Action::UPLOAD).allowed,
                "Upload permission should honor the most-specific rule");
        Require(permissions.Check("carol", {"renamer"}, "/drawings/new.dwg",
                                  dms::Action::RENAME).allowed,
                "The appended rename permission bit should be recognized");
        Require(!permissions.Check("alice", {"design"}, "/drawings/new.dwg",
                                   dms::Action::RENAME).allowed,
                "Legacy permission rows should deny rename by default");

        const auto managed_permissions_file =
            root / "etc" / "managed-permissions.csv";
        {
            std::ofstream output(managed_permissions_file);
            output << "路径,对象(部门/用户),读,写,删,手动增版,手动删版,"
                      "保存策略,上传,重命名/移动\n"
                   << "/secure/,design,1,0,0,0,0,0,0,0\n";
        }
        dms::CsvPermissionProvider managed_permissions(
            managed_permissions_file);
        const auto permission_snapshot =
            managed_permissions.ReadAdminSnapshot();
        Require(permission_snapshot.rules.size() == 1 &&
                    permission_snapshot.revision.size() == 64,
                "Admin permission snapshots should include rules and SHA-256 revision");
        auto modified_rules = permission_snapshot.rules;
        modified_rules.front().write = true;
        const auto saved_permissions = managed_permissions.ReplaceAdminRules(
            permission_snapshot.revision, modified_rules);
        Require(saved_permissions.revision != permission_snapshot.revision &&
                    managed_permissions
                        .Check("alice", {"design"}, "/secure/file.dwg",
                               dms::Action::WRITE)
                        .allowed,
                "Admin permission updates should atomically update active ACL rules");
        const auto stable_permission_contents = [&] {
            std::ifstream input(managed_permissions_file, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(input), {});
        }();
        bool rejected_stale_permissions = false;
        try {
            (void)managed_permissions.ReplaceAdminRules(
                permission_snapshot.revision, permission_snapshot.rules);
        } catch (const std::domain_error&) {
            rejected_stale_permissions = true;
        }
        Require(rejected_stale_permissions &&
                    [&] {
                        std::ifstream input(managed_permissions_file,
                                            std::ios::binary);
                        return std::string(
                                   std::istreambuf_iterator<char>(input), {}) ==
                               stable_permission_contents;
                    }(),
                "Stale permission revisions must not overwrite newer ACL changes");
        {
            std::ofstream output(managed_permissions_file,
                                 std::ios::binary | std::ios::trunc);
            output << "/broken/,design,1,0,0,0,0,2,0,0\n";
        }
        bool rejected_malformed_permissions = false;
        try {
            (void)managed_permissions.ReadAdminSnapshot();
        } catch (const std::runtime_error&) {
            rejected_malformed_permissions = true;
        }
        Require(rejected_malformed_permissions,
                "Admin permission management must reject malformed ACL rows");

        bool rejected = false;
        try {
            (void)dms::NormalizeLogicalPath("/drawings/../secret");
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        Require(rejected, "Dot segments must be rejected");
        Require(dms::Utf8Path("图纸.dwg").u8string() == u8"图纸.dwg",
                "UTF-8 paths should retain their Unicode filename");

        const std::string salt = "00112233445566778899aabbccddeeff";
        const auto hash = dms::AuthManager::HashPassword("test-password", salt);
        Require(dms::AuthManager::VerifyPassword("test-password", salt, hash),
                "PBKDF2 password verification should succeed");
        Require(!dms::AuthManager::VerifyPassword("wrong-password", salt, hash),
                "PBKDF2 password verification should reject a wrong password");
        dms::AuthManager auth(
            root / "etc" / "users.sqlite",
            root / "etc" / "users.sqlite.migrated", permissions_file,
            {{"qa", salt, hash, {"qa"}, true},
             {"alice", salt, hash, {"design"}, false}},
            permissions.Objects());
        const auto login = auth.Login("qa", "test-password");
        Require(login.has_value(), "Valid credentials should create a session");
        const auto token = login->at("token").get<std::string>();
        Require(login->at("is_admin").get<bool>(),
                "Login response should report the database administrator flag");
        const auto session = auth.Resolve(token);
        Require(session && session->user == "qa",
                "A newly created session should resolve to its user");
        const auto accounts = auth.ListUsers();
        const auto initial_groups = auth.Groups();
        Require(accounts.size() == 2 &&
                    std::find(initial_groups.begin(), initial_groups.end(),
                              "renamer") != initial_groups.end() &&
                    std::find(initial_groups.begin(), initial_groups.end(),
                              "review") != initial_groups.end(),
                "Initial migration should populate users and existing groups");

        const auto alice = std::find_if(
            accounts.begin(), accounts.end(),
            [](const dms::UserAccount& account) {
                return account.user == "alice";
            });
        Require(alice != accounts.end(),
                "The migrated account should be present in SQLite");
        auth.UpdateUser(alice->id, "alice-renamed", {"design"}, false, true);
        dms::CsvPermissionProvider renamed_permissions(permissions_file);
        Require(renamed_permissions.Check(
                    "alice-renamed", {}, "/drawings/plan.dwg",
                    dms::Action::READ).allowed,
                "Renaming a user should preserve exact user-specific ACL rules");
        const auto renamed_users = auth.ListUsers();
        const auto renamed = std::find_if(
            renamed_users.begin(), renamed_users.end(),
            [](const dms::UserAccount& account) {
                return account.user == "alice-renamed";
            });
        Require(renamed != renamed_users.end(),
                "User rename should update the SQLite account");
        auth.DeleteUser(renamed->id);
        dms::CsvPermissionProvider deleted_permissions(permissions_file);
        const auto remaining_objects = deleted_permissions.Objects();
        Require(std::find(remaining_objects.begin(), remaining_objects.end(),
                          "alice-renamed") == remaining_objects.end(),
                "Deleting a user should remove stale user-specific ACL rules");

        const auto created_id = auth.CreateUser(
            "newuser", "new-user-initial-password", {"design"}, false);
        const auto new_user_login =
            auth.Login("newuser", "new-user-initial-password");
        Require(new_user_login.has_value(),
                "New SQLite users should be able to log in");
        const auto new_user_token =
            new_user_login->at("token").get<std::string>();
        const auto revoked = auth.ResetPassword(
            created_id, "new-user-reset-password");
        Require(std::find(revoked.begin(), revoked.end(), new_user_token) !=
                    revoked.end() &&
                    !auth.Resolve(new_user_token),
                "Password reset should revoke all existing sessions");
        const auto reenabled = auth.UpdateUser(
            created_id, "newuser", {"design"}, false, false);
        (void)reenabled;
        Require(!auth.Login("newuser", "new-user-reset-password"),
                "Disabled accounts must not authenticate");
        auth.UpdateUser(created_id, "newuser", {"design"}, false, true);
        Require(auth.Login("newuser", "new-user-reset-password").has_value(),
                "Re-enabling an account should restore login");

        const auto groups_before_rename = auth.ListGroupAccounts();
        const auto design_group = std::find_if(
            groups_before_rename.begin(), groups_before_rename.end(),
            [](const dms::GroupAccount& group) {
                return group.name == "design";
            });
        Require(design_group != groups_before_rename.end() &&
                    design_group->member_count == 1,
                "Group management should report the current member count");
        auth.RenameGroup(design_group->id, "design-renamed");
        const auto users_after_group_rename = auth.ListUsers();
        const auto renamed_group_user = std::find_if(
            users_after_group_rename.begin(), users_after_group_rename.end(),
            [created_id](const dms::UserAccount& account) {
                return account.id == created_id;
            });
        Require(renamed_group_user != users_after_group_rename.end() &&
                    renamed_group_user->groups ==
                        std::vector<std::string>{"design-renamed"},
                "Group renaming should preserve membership through its stable ID");
        dms::CsvPermissionProvider group_renamed_permissions(permissions_file);
        Require(group_renamed_permissions.Check(
                    "someone", {"design-renamed"}, "/drawings/plan.dwg",
                    dms::Action::WRITE).allowed,
                "Group renaming should preserve its exact ACL rules");
        bool rejected_used_group_delete = false;
        try {
            auth.DeleteGroup(design_group->id);
        } catch (const std::domain_error&) {
            rejected_used_group_delete = true;
        }
        Require(rejected_used_group_delete,
                "Groups with users or ACL rules must not be deleted");
        const auto empty_group_id = auth.CreateGroup("empty-group");
        auth.DeleteGroup(empty_group_id);

        bool rejected_last_admin = false;
        const auto administrator = std::find_if(
            accounts.begin(), accounts.end(),
            [](const dms::UserAccount& account) { return account.admin; });
        Require(administrator != accounts.end(),
                "The migrated administrator should remain marked admin");
        try {
            auth.UpdateUser(administrator->id, administrator->user,
                            administrator->groups, false, true);
        } catch (const std::domain_error&) {
            rejected_last_admin = true;
        }
        Require(rejected_last_admin,
                "The last enabled administrator must not be demoted");

        auth.Logout(token);
        Require(!auth.Resolve(token), "Logout should revoke the session");
        for (int i = 0; i < 5; ++i) {
            Require(!auth.Login("qa", "wrong-password"),
                    "Invalid credentials should be rejected");
        }
        Require(!auth.Login("qa", "test-password"),
                "Repeated failures should temporarily rate-limit the account");

        dms::server::NotificationBus notifications;
        notifications.Subscribe("session");
        for (int i = 0; i < 150; ++i) {
            notifications.Publish(std::to_string(i));
        }
        const auto messages = notifications.Take("session");
        Require(messages.size() == 3,
                "Taking notifications should return only the latest three messages");
        Require(messages.front().at("text") == "147" &&
                    messages.back().at("text") == "149",
                "Taking notifications should discard old messages");
        Require(notifications.Take("session").empty(),
                "Taking notifications should clear the mailbox");

        notifications.PublishLockState("/drawing.dwg", "alice", "old");
        notifications.Publish("First message");
        notifications.PublishLockState("/drawing.dwg", "bob", "new");
        notifications.PublishLockState("/other.dwg", "carol", "latest");
        notifications.Publish("Second message");
        const auto coalesced = notifications.Take("session");
        std::size_t drawing_lock_count = 0;
        bool latest_drawing_lock = false;
        for (const auto& message : coalesced) {
            if (message.value("type", std::string{}) == "lock" &&
                message.value("path", std::string{}) == "/drawing.dwg") {
                ++drawing_lock_count;
                latest_drawing_lock =
                    message.value("user", std::string{}) == "bob" &&
                    message.value("locked_at", std::string{}) == "new";
            }
        }
        Require(drawing_lock_count == 1 && latest_drawing_lock,
                "Lock notifications should keep the latest state per path");
        Require(coalesced.size() == 4,
                "Lock notifications should be coalesced by path");

        const auto config_file = root / "etc" / "config.json";
        const auto base_config = nlohmann::json{
            {"root", root.string()},
            {"listen_address", "127.0.0.1"},
            {"port", 8080},
            {"refresh_token", std::string(64, 'a')},
            {"users", nlohmann::json::array({
                {{"user", "qa"}, {"pass_salt", salt},
                 {"pass_hash", hash}, {"groups", nlohmann::json::array({"qa"})},
                 {"admin", true}}
            })}
        };
        {
            std::ofstream config(config_file);
            config << base_config.dump(2);
        }
        std::filesystem::permissions(
            config_file,
            std::filesystem::perms::owner_read |
                std::filesystem::perms::owner_write,
            std::filesystem::perm_options::replace);
        const auto config_without_tls = dms::Config::Load(config_file);
        Require(config_without_tls.tls_cert_file.empty() &&
                    config_without_tls.tls_key_file.empty(),
                "Existing configurations should remain loopback HTTP compatible");
        Require(config_without_tls.PendingFile() ==
                    root / "admin" / "pending_delete.csv",
                "Pending approvals should be stored outside the served file store");
        Require(config_without_tls.UploadAllowlistFile() ==
                    root / "etc" / "upload-allowlist.txt" &&
                    config_without_tls.UploadDenylistFile() ==
                    root / "etc" / "upload-denylist.txt",
                "Upload extension lists should be stored under etc");

        const auto allowlist = config_without_tls.UploadAllowlistFile();
        const auto denylist = config_without_tls.UploadDenylistFile();
        {
            std::ofstream output(allowlist);
            output << "# supported file types\n"
                   << "dwg\n.PDF\nblocked\n.exe\n";
        }
        {
            std::ofstream output(denylist);
            output << " pdf \nblocked\n";
        }
        const dms::UploadExtensionPolicy extension_policy(allowlist, denylist);
        Require(extension_policy.IsAllowed("drawing.DWG"),
                "Extension allowlist should be case-insensitive");
        Require(!extension_policy.IsAllowed("report.pdf"),
                "Denylist should override an allowlist entry");
        Require(!extension_policy.IsAllowed("program.exe"),
                "Protected executable extensions must remain denied");
        Require(!extension_policy.IsAllowed("README"),
                "Files without extensions should be rejected");
        const auto effective_extensions =
            extension_policy.AllowedExtensions();
        Require(effective_extensions.size() == 1 &&
                    effective_extensions.front() == "dwg",
                "Client policy should expose only effective allowed extensions");

        {
            std::ofstream output(allowlist);
            output << "dwg;exe\n";
        }
        bool rejected_invalid_extension_list = false;
        try {
            (void)dms::UploadExtensionPolicy(allowlist, denylist);
        } catch (const std::runtime_error&) {
            rejected_invalid_extension_list = true;
        }
        Require(rejected_invalid_extension_list,
                "Malformed extension lists must fail closed");

        auto tls_config = base_config;
        tls_config["tls_cert_file"] = "/tmp/dms-test/server.crt";
        tls_config["tls_key_file"] = "/tmp/dms-test/server.key";
        tls_config["tls_ca_file"] = "/tmp/dms-test/root-ca.crt";
        {
            std::ofstream config(config_file);
            config << tls_config.dump(2);
        }
        const auto loaded_tls = dms::Config::Load(config_file);
        Require(loaded_tls.tls_cert_file == "/tmp/dms-test/server.crt" &&
                    loaded_tls.tls_key_file == "/tmp/dms-test/server.key" &&
                    loaded_tls.tls_ca_file == "/tmp/dms-test/root-ca.crt",
                "TLS certificate and key configuration should load");
        tls_config.erase("tls_key_file");
        {
            std::ofstream config(config_file);
            config << tls_config.dump(2);
        }
        bool rejected_partial_tls = false;
        try {
            (void)dms::Config::Load(config_file);
        } catch (const std::runtime_error&) {
            rejected_partial_tls = true;
        }
        Require(rejected_partial_tls,
                "A partial TLS certificate/key configuration must be rejected");

        const auto pending_file = config_without_tls.PendingFile();
        std::filesystem::create_directories(pending_file.parent_path());
        {
            std::ofstream pending(pending_file);
        }
        dms::PendingDeleteStore pending(pending_file);
        pending.Add({"alice", "/drawings/old", 0, "2026-10-26T00:00:00Z"});
        Require(pending.IsHidden("/drawings/old/plan.dwg"),
                "Pending folder deletion should hide descendant paths");
        Require(!pending.IsHidden("/drawings/older/plan.dwg"),
                "Pending folder deletion must not hide similarly prefixed siblings");

        const auto file_store = root / "filestore";
        std::filesystem::create_directories(file_store / "drawings");
        {
            std::ofstream file(file_store / "drawings" / "plan.dwg");
            file << "drawing";
        }
        dms::TreeIndex tree;
        tree.Build(file_store);
        Require(tree.Children("/").size() == 1,
                "Tree index should include the top-level directory");
        Require(tree.Children("/drawings").size() == 1,
                "Tree index should include files under directories");
        tree.Upsert("/drawings/new.dwg", false);
        Require(tree.Children("/drawings").size() == 2,
                "Tree index should accept newly created files");
        tree.Move("/drawings", "/archive", true);
        Require(tree.Children("/archive").size() == 2,
                "Tree index should preserve descendants after a directory move");
        tree.Remove("/archive");
        Require(tree.Children("/").empty(),
                "Tree index should remove deleted subtrees");

        std::filesystem::remove_all(root);
        std::cout << "All core tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::filesystem::remove_all(root);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
