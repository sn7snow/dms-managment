// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "dms/permission_provider.hpp"

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

struct sqlite3;

namespace dms {

struct UserAccount {
    std::string user;
    std::string pass_salt;
    std::string pass_hash;
    std::vector<std::string> groups;
    bool admin = false;
    bool enabled = true;
    std::int64_t id = 0;
};

struct GroupAccount {
    std::int64_t id = 0;
    std::string name;
    std::int64_t member_count = 0;
};

struct Config {
    std::filesystem::path root;
    std::string listen_address = "127.0.0.1";
    std::uint16_t port = 8080;
    std::string refresh_token;
    std::string tls_cert_file;
    std::string tls_key_file;
    std::string tls_ca_file;
    std::vector<UserAccount> users;

    static Config Load(const std::filesystem::path& file);
    std::filesystem::path Etc() const;
    std::filesystem::path UsersDatabaseFile() const;
    std::filesystem::path UserMigrationMarkerFile() const;
    std::filesystem::path FileStore() const;
    std::filesystem::path VersionStore() const;
    std::filesystem::path Logs() const;
    std::filesystem::path PermissionsFile() const;
    std::filesystem::path UploadAllowlistFile() const;
    std::filesystem::path UploadDenylistFile() const;
    std::filesystem::path PendingFile() const;
    std::filesystem::path MetadataFile() const;
};

class UploadExtensionPolicy {
public:
    UploadExtensionPolicy(const std::filesystem::path& allowlist_file,
                          const std::filesystem::path& denylist_file);
    bool IsAllowed(const std::string& filename) const;
    std::vector<std::string> AllowedExtensions() const;

private:
    std::unordered_set<std::string> allowed_;
    std::unordered_set<std::string> denied_;
};

class AuthManager {
public:
    AuthManager(const std::filesystem::path& database_file,
                const std::filesystem::path& migration_marker,
                const std::filesystem::path& permissions_file,
                std::vector<UserAccount> users,
                std::vector<std::string> permission_objects);
    ~AuthManager();
    AuthManager(const AuthManager&) = delete;
    AuthManager& operator=(const AuthManager&) = delete;
    std::optional<nlohmann::json> Login(const std::string& user,
                                        const std::string& password,
                                        const std::string& client_ip = {});
    std::optional<UserAccount> Resolve(const std::string& token) const;
    void Logout(const std::string& token);
    std::vector<UserAccount> ListUsers() const;
    std::vector<std::string> Groups() const;
    std::vector<GroupAccount> ListGroupAccounts() const;
    void SyncPermissionGroups(const std::vector<std::string>& objects);
    std::int64_t CreateGroup(const std::string& name);
    void RenameGroup(std::int64_t id, const std::string& name);
    void DeleteGroup(std::int64_t id);
    std::int64_t CreateUser(const std::string& user,
                            const std::string& password,
                            const std::vector<std::string>& groups,
                            bool admin);
    std::vector<std::string> UpdateUser(
        std::int64_t id, const std::string& user,
        const std::vector<std::string>& groups, bool admin, bool enabled);
    std::vector<std::string> ResetPassword(
        std::int64_t id, const std::string& password);
    std::vector<std::string> DeleteUser(std::int64_t id);
    std::vector<std::string> Sweep();
    static bool VerifyPassword(const std::string& password,
                               const std::string& salt_hex,
                               const std::string& hash_hex);
    static std::string HashPassword(const std::string& password,
                                    const std::string& salt_hex);

private:
    struct FailureState {
        int count = 0;
        std::chrono::steady_clock::time_point until{};
        std::chrono::steady_clock::time_point last_failure{};
    };

    struct Session {
        std::int64_t user_id = 0;
        std::chrono::steady_clock::time_point expire_at;
    };

    static constexpr std::size_t kMaxFailureEntries = 4096;

    UserAccount GetUserByName(const std::string& user) const;
    UserAccount GetUserById(std::int64_t id) const;
    std::string GetGroupName(std::int64_t id) const;
    std::vector<std::string> GetGroups(std::int64_t id) const;
    void ReplaceGroupsLocked(std::int64_t id,
                             const std::vector<std::string>& groups);
    void InitializeSchema(const std::vector<UserAccount>& users,
                         const std::vector<std::string>& permission_objects);
    void RecoverPermissionMutation();
    bool PreparePermissionMutation(
        const std::string& old_name,
        const std::optional<std::string>& new_name,
        std::int64_t subject_id, bool group_subject = false);
    void FinishPermissionMutation();
    std::filesystem::path database_file_;
    std::filesystem::path migration_marker_;
    std::filesystem::path permissions_file_;
    ::sqlite3* database_ = nullptr;
    std::string dummy_salt_;
    std::string dummy_hash_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, FailureState> failures_;
    std::unordered_map<std::string, Session> tokens_;
};

class AuditLog {
public:
    explicit AuditLog(std::filesystem::path directory);
    ~AuditLog();
    void Write(std::string user, std::string ip, std::string operation,
               std::string path, std::string detail);

private:
    static constexpr std::size_t kMaxQueue = 10000;
    void Run();
    std::filesystem::path directory_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<nlohmann::json> queue_;
    std::size_t dropped_ = 0;
    bool stopping_ = false;
    std::thread worker_;
};

struct PendingDelete {
    std::string user;
    std::string path;
    int status = 0;
    std::string requested_at;
};

class PendingDeleteStore {
public:
    explicit PendingDeleteStore(std::filesystem::path file);
    void Reload();
    void Add(const PendingDelete& pending);
    void RemoveResolved();
    std::vector<PendingDelete> Records() const;
    bool IsHidden(const std::string& logical_path) const;
    const std::filesystem::path& File() const { return file_; }

private:
    std::filesystem::path file_;
    mutable std::mutex mutex_;
    std::vector<PendingDelete> records_;
};

class FileLocks {
public:
    using Guard = std::unique_lock<std::mutex>;
    Guard Acquire(const std::string& path);
    std::vector<Guard> AcquireAll();

private:
    std::array<std::mutex, 256> shards_;
};

struct TreeNode {
    std::string name;
    std::string path;
    bool directory = false;
};

class TreeIndex {
public:
    void Build(const std::filesystem::path& root);
    std::vector<TreeNode> Children(const std::string& directory) const;
    void Upsert(const std::string& path, bool directory);
    void Remove(const std::string& path);
    void Move(const std::string& from, const std::string& to, bool directory);

private:
    mutable std::shared_mutex mutex_;
    std::unordered_map<std::string, std::vector<TreeNode>> children_;
};

std::filesystem::path ResolveSafePath(const std::filesystem::path& root,
                                      const std::string& logical_path);
std::filesystem::path Utf8Path(const std::string& value);
std::string UtcTimestamp();
std::string MakeRandomToken();
std::string ToHex(const unsigned char* data, std::size_t size);
std::vector<unsigned char> FromHex(const std::string& hex);

}  // namespace dms
