// SPDX-License-Identifier: GPL-3.0-or-later
#include "dms/storage.hpp"

#include <openssl/crypto.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <sstream>
#include <system_error>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace dms {
namespace {

class Statement {
public:
    Statement(sqlite3* database, const char* sql) : database_(database) {
        if (sqlite3_prepare_v2(database_, sql, -1, &statement_, nullptr) !=
            SQLITE_OK) {
            throw std::runtime_error(
                std::string("SQLite prepare failed: ") +
                sqlite3_errmsg(database_));
        }
    }

    ~Statement() { sqlite3_finalize(statement_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    sqlite3_stmt* get() const { return statement_; }

    void BindText(int index, const std::string& value) {
        if (sqlite3_bind_text(statement_, index, value.data(),
                              static_cast<int>(value.size()),
                              SQLITE_TRANSIENT) != SQLITE_OK) {
            throw std::runtime_error(
                std::string("SQLite bind failed: ") +
                sqlite3_errmsg(database_));
        }
    }

    void BindInt64(int index, std::int64_t value) {
        if (sqlite3_bind_int64(statement_, index, value) != SQLITE_OK) {
            throw std::runtime_error(
                std::string("SQLite bind failed: ") +
                sqlite3_errmsg(database_));
        }
    }

    void BindInt(int index, int value) {
        if (sqlite3_bind_int(statement_, index, value) != SQLITE_OK) {
            throw std::runtime_error(
                std::string("SQLite bind failed: ") +
                sqlite3_errmsg(database_));
        }
    }

    bool StepRow() {
        const int result = sqlite3_step(statement_);
        if (result == SQLITE_ROW) return true;
        if (result == SQLITE_DONE) return false;
        throw std::runtime_error(
            std::string("SQLite query failed: ") + sqlite3_errmsg(database_));
    }

    void StepDone() {
        if (sqlite3_step(statement_) != SQLITE_DONE) {
            throw std::runtime_error(
                std::string("SQLite update failed: ") +
                sqlite3_errmsg(database_));
        }
    }

private:
    sqlite3* database_ = nullptr;
    sqlite3_stmt* statement_ = nullptr;
};

void Exec(sqlite3* database, const char* sql) {
    char* error = nullptr;
    const int result = sqlite3_exec(database, sql, nullptr, nullptr, &error);
    if (result != SQLITE_OK) {
        const std::string message =
            error == nullptr ? sqlite3_errmsg(database) : error;
        sqlite3_free(error);
        throw std::runtime_error("SQLite command failed: " + message);
    }
}

class Transaction {
public:
    explicit Transaction(sqlite3* database) : database_(database) {
        Exec(database_, "BEGIN IMMEDIATE");
    }
    ~Transaction() {
        if (active_) sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    void Commit() {
        Exec(database_, "COMMIT");
        active_ = false;
    }

private:
    sqlite3* database_;
    bool active_ = true;
};

std::string ColumnText(sqlite3_stmt* statement, int column) {
    const auto* value = sqlite3_column_text(statement, column);
    const int size = sqlite3_column_bytes(statement, column);
    return value == nullptr
               ? std::string{}
               : std::string(reinterpret_cast<const char*>(value),
                             static_cast<std::size_t>(size));
}

void EnsurePrivateFile(const std::filesystem::path& path) {
#ifndef _WIN32
    const auto status = std::filesystem::symlink_status(path);
    if (std::filesystem::is_symlink(status)) {
        throw std::runtime_error("Refusing symbolic-link user database file");
    }
    if (status.type() == std::filesystem::file_type::not_found) {
        const int descriptor = ::open(
            path.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC | O_NOFOLLOW,
            0600);
        if (descriptor < 0) {
            throw std::runtime_error(
                "Cannot securely create user database: " +
                std::string(std::strerror(errno)));
        }
        if (::fsync(descriptor) != 0) {
            const int error = errno;
            ::close(descriptor);
            throw std::runtime_error(
                "Cannot sync user database: " +
                std::string(std::strerror(error)));
        }
        ::close(descriptor);
    } else if (!std::filesystem::is_regular_file(status)) {
        throw std::runtime_error("User database path is not a regular file");
    }
    if (::chmod(path.c_str(), 0600) != 0) {
        throw std::runtime_error("Cannot restrict user database permissions: " +
                                 std::string(std::strerror(errno)));
    }
#else
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(path))) {
        throw std::runtime_error("Refusing symbolic-link user database file");
    }
#endif
}

void WritePrivateFile(const std::filesystem::path& path,
                      const std::string& contents, bool exclusive) {
#ifndef _WIN32
    const int flags = O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW |
                      (exclusive ? O_EXCL : O_TRUNC);
    const int descriptor = ::open(path.c_str(), flags, 0600);
    if (descriptor < 0) {
        throw std::runtime_error("Cannot create protected file " +
                                 path.string() + ": " +
                                 std::strerror(errno));
    }
    std::size_t offset = 0;
    while (offset < contents.size()) {
        const auto written =
            ::write(descriptor, contents.data() + offset,
                    contents.size() - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) {
            const int error = errno;
            ::close(descriptor);
            throw std::runtime_error("Cannot write protected file " +
                                     path.string() + ": " +
                                     std::strerror(error));
        }
        offset += static_cast<std::size_t>(written);
    }
    if (::fsync(descriptor) != 0) {
        const int error = errno;
        ::close(descriptor);
        throw std::runtime_error("Cannot sync protected file " +
                                 path.string() + ": " +
                                 std::strerror(error));
    }
    if (::close(descriptor) != 0) {
        throw std::runtime_error("Cannot close protected file " +
                                 path.string() + ": " +
                                 std::strerror(errno));
    }
#else
    if (exclusive && std::filesystem::exists(path)) {
        throw std::runtime_error("Protected file already exists");
    }
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("Cannot create protected file");
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    output.flush();
    if (!output) throw std::runtime_error("Cannot write protected file");
#endif
}

std::string ReadFile(const std::filesystem::path& path,
                     std::size_t max_bytes = 16 * 1024 * 1024) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (error || std::filesystem::is_symlink(status) ||
        !std::filesystem::is_regular_file(status)) {
        throw std::runtime_error("Protected file is missing or unsafe: " +
                                 path.string());
    }
    const auto size = std::filesystem::file_size(path);
    if (size > max_bytes) {
        throw std::runtime_error("Protected file exceeds its size limit");
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw std::runtime_error("Cannot read protected file: " + path.string());
    }
    return std::string(std::istreambuf_iterator<char>(input),
                       std::istreambuf_iterator<char>());
}

void SyncDirectory(const std::filesystem::path& directory) {
#ifndef _WIN32
    const int descriptor =
        ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor < 0) {
        throw std::runtime_error("Cannot open directory for sync: " +
                                 directory.string());
    }
    const int result = ::fsync(descriptor);
    const int error = errno;
    ::close(descriptor);
    if (result != 0) {
        throw std::runtime_error("Cannot sync directory " +
                                 directory.string() + ": " +
                                 std::strerror(error));
    }
#else
    (void)directory;
#endif
}

std::string CsvField(const std::string& field) {
    if (field.find_first_of(",\"\r\n") == std::string::npos) return field;
    std::string encoded = "\"";
    for (const char ch : field) {
        if (ch == '"') encoded.push_back('"');
        encoded.push_back(ch);
    }
    encoded.push_back('"');
    return encoded;
}

std::string RewritePermissionSubject(const std::string& contents,
                                     const std::string& old_name,
                                     const std::optional<std::string>& new_name) {
    std::istringstream input(contents);
    std::ostringstream output;
    std::string line;
    while (std::getline(input, line)) {
        const bool crlf = !line.empty() && line.back() == '\r';
        if (crlf) line.pop_back();
        const auto fields = ParseCsvRow(line);
        if (fields.size() >= 2 && fields[1] == old_name) {
            if (fields.size() != 8 && fields.size() != 9 &&
                fields.size() != 10) {
                throw std::runtime_error(
                    "Cannot safely change a malformed matching permissions.csv row");
            }
            if (new_name) {
                auto updated = fields;
                updated[1] = *new_name;
                for (std::size_t index = 0; index < updated.size(); ++index) {
                    if (index != 0) output << ',';
                    output << CsvField(updated[index]);
                }
                if (crlf) output << '\r';
            }
        } else {
            output << line;
            if (crlf) output << '\r';
        }
        if (!input.eof()) output << '\n';
    }
    return output.str();
}

void AtomicReplace(const std::filesystem::path& source,
                   const std::filesystem::path& target) {
    std::error_code error;
    std::filesystem::rename(source, target, error);
    if (error) {
        throw std::runtime_error("Cannot install permissions file update: " +
                                 error.message());
    }
    SyncDirectory(target.parent_path());
}

void ValidatePassword(const std::string& password) {
    if (password.size() < 9 || password.size() > 256) {
        throw std::invalid_argument(
            "Password must contain between 9 and 256 bytes");
    }
}

void ValidateUserName(const std::string& user) {
    if (user.empty() || user.size() > 64 ||
        user.find_first_of(",\r\n\t") != std::string::npos ||
        user == "@all" ||
        std::isspace(static_cast<unsigned char>(user.front())) ||
        std::isspace(static_cast<unsigned char>(user.back()))) {
        throw std::invalid_argument("Invalid username");
    }
    for (const unsigned char ch : user) {
        if (ch < 0x20 || ch == 0x7f) {
            throw std::invalid_argument("Invalid username");
        }
    }
}

void ValidateGroupName(const std::string& group) {
    if (group.empty() || group.size() > 128 || group == "@all" ||
        group.find_first_of(",\r\n") != std::string::npos ||
        std::isspace(static_cast<unsigned char>(group.front())) ||
        std::isspace(static_cast<unsigned char>(group.back()))) {
        throw std::invalid_argument("Invalid group name");
    }
    for (const unsigned char ch : group) {
        if (ch < 0x20 || ch == 0x7f) {
            throw std::invalid_argument("Invalid group name");
        }
    }
}

}  // namespace

AuthManager::AuthManager(
    const std::filesystem::path& database_file,
    const std::filesystem::path& migration_marker,
    const std::filesystem::path& permissions_file,
    std::vector<UserAccount> users,
    std::vector<std::string> permission_objects)
    : database_file_(database_file),
      migration_marker_(migration_marker),
      permissions_file_(permissions_file),
      dummy_salt_(MakeRandomToken()),
      dummy_hash_(MakeRandomToken()) {
    std::filesystem::create_directories(database_file_.parent_path());
#ifndef _WIN32
    std::filesystem::permissions(
        database_file_.parent_path(), std::filesystem::perms::owner_all,
        std::filesystem::perm_options::replace);
#endif
    const auto database_status = std::filesystem::symlink_status(database_file_);
    const bool database_exists =
        database_status.type() != std::filesystem::file_type::not_found;
    const auto marker_status = std::filesystem::symlink_status(migration_marker_);
    if (std::filesystem::is_symlink(database_status) ||
        std::filesystem::is_symlink(marker_status)) {
        throw std::runtime_error("Refusing symbolic link in user database state");
    }
    if (!database_exists &&
        marker_status.type() != std::filesystem::file_type::not_found) {
        throw std::runtime_error(
            "User database is missing after migration; restore its protected "
            "backup instead of re-importing stale config.json accounts");
    }

    EnsurePrivateFile(database_file_);
    const int open_result = sqlite3_open_v2(
        database_file_.c_str(), &database_,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        nullptr);
    if (open_result != SQLITE_OK) {
        const std::string message =
            database_ == nullptr ? "unknown SQLite error"
                                 : sqlite3_errmsg(database_);
        if (database_ != nullptr) sqlite3_close(database_);
        database_ = nullptr;
        throw std::runtime_error("Cannot open SQLite user database: " + message);
    }
    try {
#ifndef _WIN32
        if (::chmod(database_file_.c_str(), 0600) != 0) {
            throw std::runtime_error(
                "Cannot restrict user database permissions");
        }
#endif
        sqlite3_busy_timeout(database_, 5000);
        const int defensive_result = sqlite3_db_config(
            database_, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
        if (defensive_result != SQLITE_OK) {
            throw std::runtime_error(
                std::string("Cannot enable SQLite defensive mode: ") +
                sqlite3_errmsg(database_));
        }
        Exec(database_, "PRAGMA foreign_keys=ON");
        Exec(database_, "PRAGMA journal_mode=DELETE");
        Exec(database_, "PRAGMA synchronous=FULL");
        Exec(database_, "PRAGMA trusted_schema=OFF");
        InitializeSchema(users, permission_objects);
        RecoverPermissionMutation();
    } catch (...) {
        sqlite3_close(database_);
        database_ = nullptr;
        throw;
    }
}

AuthManager::~AuthManager() {
    if (database_ != nullptr) sqlite3_close(database_);
}

void AuthManager::InitializeSchema(
    const std::vector<UserAccount>& users,
    const std::vector<std::string>& permission_objects) {
    const int schema_version = [&] {
        Statement statement(database_, "PRAGMA user_version");
        return statement.StepRow()
                   ? sqlite3_column_int(statement.get(), 0)
                   : 0;
    }();
    if (schema_version > 1) {
        throw std::runtime_error("User database schema is newer than this server");
    }
    if (schema_version == 0) {
        Exec(database_,
             "CREATE TABLE users ("
             "id INTEGER PRIMARY KEY,"
             "username TEXT NOT NULL UNIQUE COLLATE BINARY,"
             "password_salt TEXT NOT NULL,"
             "password_hash TEXT NOT NULL,"
             "is_admin INTEGER NOT NULL CHECK(is_admin IN (0,1)),"
             "is_enabled INTEGER NOT NULL CHECK(is_enabled IN (0,1)),"
             "created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP);"
             "CREATE TABLE dms_groups ("
             "id INTEGER PRIMARY KEY,"
             "name TEXT NOT NULL UNIQUE COLLATE BINARY);"
             "CREATE TABLE user_groups ("
             "user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,"
             "group_id INTEGER NOT NULL REFERENCES dms_groups(id) ON DELETE RESTRICT,"
             "PRIMARY KEY(user_id, group_id));"
             "CREATE TABLE reserved_usernames ("
             "username TEXT PRIMARY KEY COLLATE BINARY);"
             "PRAGMA user_version=1;");
    }

    const bool marker_exists =
        std::filesystem::exists(migration_marker_);
    const auto user_count = [&] {
        Statement statement(database_, "SELECT COUNT(*) FROM users");
        if (!statement.StepRow()) {
            throw std::runtime_error("Cannot read user database state");
        }
        return sqlite3_column_int64(statement.get(), 0);
    }();
    if (user_count == 0) {
        if (marker_exists) {
            throw std::runtime_error(
                "User database migration was previously started but the database "
                "has no accounts; restore a backup or complete migration manually");
        }
        if (users.empty()) {
            throw std::runtime_error(
                "No users are configured and the SQLite user database is empty");
        }
        std::set<std::string> group_names;
        std::set<std::string> usernames;
        for (const auto& account : users) {
            ValidateUserName(account.user);
            if (!usernames.insert(account.user).second) {
                throw std::runtime_error("Duplicate configured user");
            }
            for (const auto& group : account.groups) {
                if (group.empty() || group.size() > 128 ||
                    group == "@all" ||
                    group.find_first_of(",\r\n") != std::string::npos) {
                    throw std::runtime_error("Invalid configured group name");
                }
                group_names.insert(group);
            }
        }
        for (const auto& object : permission_objects) {
            if (!object.empty() && object != "@all" &&
                !usernames.contains(object)) {
                group_names.insert(object);
            }
        }

        const auto marker_parent = migration_marker_.parent_path();
        const auto marker_temp =
            marker_parent / (migration_marker_.filename().string() + ".tmp." +
                             MakeRandomToken());
        WritePrivateFile(marker_temp, "user-db-v1\n", true);
        AtomicReplace(marker_temp, migration_marker_);

        try {
            Transaction transaction(database_);
            for (const auto& group : group_names) {
                Statement insert_group(
                    database_, "INSERT INTO dms_groups(name) VALUES(?)");
                insert_group.BindText(1, group);
                insert_group.StepDone();
            }
            for (const auto& account : users) {
                Statement insert_user(
                    database_,
                    "INSERT INTO users(username,password_salt,password_hash,"
                    "is_admin,is_enabled) VALUES(?,?,?,?,1)");
                insert_user.BindText(1, account.user);
                insert_user.BindText(2, account.pass_salt);
                insert_user.BindText(3, account.pass_hash);
                insert_user.BindInt(4, account.admin ? 1 : 0);
                insert_user.StepDone();
                const auto user_id = sqlite3_last_insert_rowid(database_);
                for (const auto& group : account.groups) {
                    Statement membership(
                        database_,
                        "INSERT INTO user_groups(user_id,group_id) "
                        "SELECT ?,id FROM dms_groups WHERE name=?");
                    membership.BindInt64(1, user_id);
                    membership.BindText(2, group);
                    membership.StepDone();
                    if (sqlite3_changes(database_) != 1) {
                        throw std::runtime_error(
                            "Could not import configured group membership");
                    }
                }
            }
            transaction.Commit();
        } catch (...) {
            std::error_code ignored;
            std::filesystem::remove(migration_marker_, ignored);
            throw;
        }
    } else if (!marker_exists) {
        const auto marker_temp =
            migration_marker_.parent_path() /
            (migration_marker_.filename().string() + ".tmp." +
             MakeRandomToken());
        WritePrivateFile(marker_temp, "user-db-v1\n", true);
        AtomicReplace(marker_temp, migration_marker_);
    }

    Statement reserved(
        database_,
        "INSERT OR IGNORE INTO reserved_usernames(username) "
        "SELECT username FROM users");
    reserved.StepDone();
}

UserAccount AuthManager::GetUserByName(const std::string& user) const {
    Statement statement(
        database_,
        "SELECT id,username,password_salt,password_hash,is_admin,is_enabled "
        "FROM users WHERE username=?");
    statement.BindText(1, user);
    if (!statement.StepRow()) return {};
    UserAccount account;
    account.id = sqlite3_column_int64(statement.get(), 0);
    account.user = ColumnText(statement.get(), 1);
    account.pass_salt = ColumnText(statement.get(), 2);
    account.pass_hash = ColumnText(statement.get(), 3);
    account.admin = sqlite3_column_int(statement.get(), 4) != 0;
    account.enabled = sqlite3_column_int(statement.get(), 5) != 0;
    account.groups = GetGroups(account.id);
    return account;
}

UserAccount AuthManager::GetUserById(std::int64_t id) const {
    Statement statement(
        database_,
        "SELECT id,username,password_salt,password_hash,is_admin,is_enabled "
        "FROM users WHERE id=?");
    statement.BindInt64(1, id);
    if (!statement.StepRow()) return {};
    UserAccount account;
    account.id = sqlite3_column_int64(statement.get(), 0);
    account.user = ColumnText(statement.get(), 1);
    account.pass_salt = ColumnText(statement.get(), 2);
    account.pass_hash = ColumnText(statement.get(), 3);
    account.admin = sqlite3_column_int(statement.get(), 4) != 0;
    account.enabled = sqlite3_column_int(statement.get(), 5) != 0;
    account.groups = GetGroups(account.id);
    return account;
}

std::string AuthManager::GetGroupName(std::int64_t id) const {
    Statement statement(database_, "SELECT name FROM dms_groups WHERE id=?");
    statement.BindInt64(1, id);
    return statement.StepRow() ? ColumnText(statement.get(), 0) : std::string{};
}

std::vector<std::string> AuthManager::GetGroups(std::int64_t id) const {
    Statement statement(
        database_,
        "SELECT g.name FROM dms_groups g JOIN user_groups ug "
        "ON ug.group_id=g.id WHERE ug.user_id=? ORDER BY g.name COLLATE BINARY");
    statement.BindInt64(1, id);
    std::vector<std::string> groups;
    while (statement.StepRow()) groups.push_back(ColumnText(statement.get(), 0));
    return groups;
}

void AuthManager::RecoverPermissionMutation() {
    const auto journal_path =
        permissions_file_.parent_path() / "user-acl-transaction.json";
    const auto status = std::filesystem::symlink_status(journal_path);
    if (status.type() == std::filesystem::file_type::not_found) return;
    if (!std::filesystem::is_regular_file(status) ||
        std::filesystem::is_symlink(status)) {
        throw std::runtime_error("Unsafe pending account ACL transaction");
    }
    const auto journal = nlohmann::json::parse(ReadFile(journal_path, 64 * 1024));
    if (!journal.is_object() ||
        !journal.contains("old_name") ||
        !journal.at("old_name").is_string() ||
        !journal.contains("new_name") ||
        !(journal.at("new_name").is_string() ||
          journal.at("new_name").is_null()) ||
        !journal.contains("backup") || !journal.at("backup").is_string() ||
        !journal.contains("temporary") ||
        !journal.at("temporary").is_string()) {
        throw std::runtime_error("Malformed pending account ACL transaction");
    }
    const auto subject_type =
        journal.value("subject_type", std::string("user"));
    if (subject_type != "user" && subject_type != "group") {
        throw std::runtime_error("Invalid ACL transaction subject type");
    }
    const auto subject_id_field =
        journal.contains("subject_id") ? "subject_id" : "user_id";
    if (!journal.contains(subject_id_field) ||
        !journal.at(subject_id_field).is_number_integer()) {
        throw std::runtime_error("Malformed pending account ACL transaction");
    }
    const auto safe_child = [&](const std::string& name) {
        const std::filesystem::path child(name);
        if (child.has_parent_path() || child.filename() != child ||
            !name.starts_with("user-acl-")) {
            throw std::runtime_error("Unsafe account ACL transaction path");
        }
        return permissions_file_.parent_path() / child;
    };
    const auto backup = safe_child(journal.at("backup").get<std::string>());
    const auto temporary = safe_child(journal.at("temporary").get<std::string>());
    const auto old_name = journal.at("old_name").get<std::string>();
    const std::optional<std::string> new_name =
        journal.at("new_name").is_null()
            ? std::nullopt
            : std::optional<std::string>(
                  journal.at("new_name").get<std::string>());
    const auto source = ReadFile(backup);
    const auto desired = RewritePermissionSubject(source, old_name, new_name);
    const auto subject_id =
        journal.at(subject_id_field).get<std::int64_t>();
    const auto current_name = subject_type == "group"
                                  ? GetGroupName(subject_id)
                                  : GetUserById(subject_id).user;
    const bool committed = new_name ? current_name == *new_name
                                    : current_name.empty();
    const bool not_committed = current_name == old_name;
    if (!committed && !not_committed) {
        throw std::runtime_error(
            "ACL transaction does not match the database state");
    }
    const auto target_content = committed ? desired : source;
    const auto current = ReadFile(permissions_file_);
    if (current != target_content) {
        const auto recovery_file =
            permissions_file_.parent_path() /
            ("user-acl-recovery-" + MakeRandomToken());
        WritePrivateFile(recovery_file, target_content, true);
        AtomicReplace(recovery_file, permissions_file_);
    }
    std::error_code ignored;
    std::filesystem::remove(temporary, ignored);
    std::filesystem::remove(journal_path, ignored);
    SyncDirectory(journal_path.parent_path());
    if (committed) {
        std::cerr << "Recovered completed ACL transaction for "
                  << old_name << '\n';
    } else {
        std::cerr << "Rolled back interrupted ACL transaction for "
                  << old_name << '\n';
    }
}

bool AuthManager::PreparePermissionMutation(
    const std::string& old_name,
    const std::optional<std::string>& new_name,
    std::int64_t subject_id, bool group_subject) {
    const auto journal_path =
        permissions_file_.parent_path() / "user-acl-transaction.json";
    if (std::filesystem::exists(journal_path)) {
        throw std::runtime_error(
            "Another account ACL transaction requires recovery");
    }
    const auto permissions_status =
        std::filesystem::symlink_status(permissions_file_);
    if (std::filesystem::is_symlink(permissions_status) ||
        !std::filesystem::is_regular_file(permissions_status)) {
        throw std::runtime_error("Permissions file is missing or unsafe");
    }
    const auto source = ReadFile(permissions_file_);
    CsvPermissionProvider permission_file(permissions_file_);
    (void)permission_file.ReadAdminSnapshot();
    if (new_name) {
        Statement collision(
            database_, group_subject
                           ? "SELECT 1 FROM users WHERE username=? LIMIT 1"
                           : "SELECT 1 FROM dms_groups WHERE name=? LIMIT 1");
        collision.BindText(1, *new_name);
        if (collision.StepRow()) {
            throw std::invalid_argument(
                group_subject
                    ? "The new group name conflicts with an existing username"
                    : "The new username conflicts with an existing group name");
        }
    }

    const auto changed =
        RewritePermissionSubject(source, old_name, new_name);
    if (group_subject) {
        Statement user_collision(
            database_, "SELECT 1 FROM users WHERE username=? LIMIT 1");
        user_collision.BindText(1, old_name);
        if (user_collision.StepRow() && changed != source) {
            throw std::domain_error(
                "Group ACL subject also matches a username; resolve the "
                "ambiguous ACL before renaming the group");
        }
    }
    if (new_name) {
        const auto target_rules =
            RewritePermissionSubject(source, *new_name, std::nullopt);
        if (target_rules != source) {
            throw std::invalid_argument(
                "The new username already has permission rules");
        }
    }
    if (changed == source) return false;

    Statement group_collision(
        database_, "SELECT 1 FROM dms_groups WHERE name=? LIMIT 1");
    group_collision.BindText(1, old_name);
    if (!group_subject && group_collision.StepRow()) {
        throw std::invalid_argument(
            "User name matches a group with ACL rules; rename/delete is unsafe");
    }

    const auto token = MakeRandomToken();
    const auto directory = permissions_file_.parent_path();
    const auto backup_name = "user-acl-backup-" + token + ".csv";
    const auto temporary_name = "user-acl-temporary-" + token + ".csv";
    const auto backup = directory / backup_name;
    const auto temporary = directory / temporary_name;
    WritePrivateFile(backup, source, true);
    try {
        WritePrivateFile(temporary, changed, true);
        const nlohmann::json journal{
            {"subject_type", group_subject ? "group" : "user"},
            {"subject_id", subject_id},
            {"old_name", old_name},
            {"new_name", new_name ? nlohmann::json(*new_name)
                                  : nlohmann::json(nullptr)},
            {"backup", backup_name},
            {"temporary", temporary_name}};
        WritePrivateFile(journal_path, journal.dump(), true);
        SyncDirectory(directory);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        std::filesystem::remove(backup, ignored);
        throw;
    }
    return true;
}

void AuthManager::FinishPermissionMutation() {
    const auto journal_path =
        permissions_file_.parent_path() / "user-acl-transaction.json";
    const auto journal = nlohmann::json::parse(ReadFile(journal_path, 64 * 1024));
    const auto temporary_name = journal.at("temporary").get<std::string>();
    const std::filesystem::path temporary(temporary_name);
    if (temporary.has_parent_path() || temporary.filename() != temporary ||
        !temporary_name.starts_with("user-acl-temporary-")) {
        throw std::runtime_error("Unsafe account ACL temporary path");
    }
    AtomicReplace(permissions_file_.parent_path() / temporary,
                  permissions_file_);
    std::error_code ignored;
    std::filesystem::remove(journal_path, ignored);
    SyncDirectory(journal_path.parent_path());
}

std::optional<nlohmann::json> AuthManager::Login(
    const std::string& user, const std::string& password,
    const std::string& client_ip) {
    const std::string throttle_key = user + '\n' + client_ip;
    UserAccount account;
    {
        std::lock_guard lock(mutex_);
        if (std::filesystem::exists(
                permissions_file_.parent_path() /
                "user-acl-transaction.json")) {
            return std::nullopt;
        }
        const auto failure = failures_.find(throttle_key);
        if (failure != failures_.end() && failure->second.count >= 5 &&
            std::chrono::steady_clock::now() < failure->second.until) {
            return std::nullopt;
        }
        account = GetUserByName(user);
    }
    const bool found = !account.user.empty() && account.enabled;
    const bool password_ok = VerifyPassword(
        password, found ? account.pass_salt : dummy_salt_,
        found ? account.pass_hash : dummy_hash_);
    if (!found || !password_ok) {
        const auto failed_at = std::chrono::steady_clock::now();
        std::lock_guard lock(mutex_);
        auto& failure = failures_[throttle_key];
        failure.last_failure = failed_at;
        if (failure.count < 10) ++failure.count;
        if (failure.count >= 5) {
            const int exponent = std::min(failure.count - 5, 5);
            failure.until =
                failed_at + std::chrono::seconds(std::min(60, 15 * (1 << exponent)));
        } else {
            failure.until = failed_at + std::chrono::minutes(30);
        }
        if (failures_.size() > kMaxFailureEntries) {
            failures_.erase(failures_.begin());
        }
        return std::nullopt;
    }

    const auto token = MakeRandomToken();
    std::lock_guard lock(mutex_);
    const auto current = GetUserById(account.id);
    if (current.user != account.user || !current.enabled ||
        current.pass_hash != account.pass_hash ||
        current.pass_salt != account.pass_salt) {
        return std::nullopt;
    }
    failures_.erase(throttle_key);
    tokens_.insert_or_assign(
        token, Session{account.id, std::chrono::steady_clock::now() +
                                       std::chrono::hours(8)});
    return nlohmann::json{{"token", token},
                          {"user", current.user},
                          {"user_id", current.id},
                          {"groups", current.groups},
                          {"is_admin", current.admin}};
}

std::optional<UserAccount> AuthManager::Resolve(
    const std::string& token) const {
    std::lock_guard lock(mutex_);
    if (std::filesystem::exists(
            permissions_file_.parent_path() / "user-acl-transaction.json")) {
        return std::nullopt;
    }
    const auto session = tokens_.find(token);
    if (session == tokens_.end() ||
        std::chrono::steady_clock::now() >= session->second.expire_at) {
        return std::nullopt;
    }
    const auto account = GetUserById(session->second.user_id);
    if (account.user.empty() || !account.enabled) return std::nullopt;
    return account;
}

void AuthManager::Logout(const std::string& token) {
    std::lock_guard lock(mutex_);
    tokens_.erase(token);
}

std::vector<UserAccount> AuthManager::ListUsers() const {
    std::lock_guard lock(mutex_);
    Statement statement(
        database_,
        "SELECT id,username,password_salt,password_hash,is_admin,is_enabled "
        "FROM users ORDER BY username COLLATE BINARY");
    std::vector<UserAccount> users;
    while (statement.StepRow()) {
        UserAccount account;
        account.id = sqlite3_column_int64(statement.get(), 0);
        account.user = ColumnText(statement.get(), 1);
        account.pass_salt = ColumnText(statement.get(), 2);
        account.pass_hash = ColumnText(statement.get(), 3);
        account.admin = sqlite3_column_int(statement.get(), 4) != 0;
        account.enabled = sqlite3_column_int(statement.get(), 5) != 0;
        account.groups = GetGroups(account.id);
        users.push_back(std::move(account));
    }
    return users;
}

std::vector<std::string> AuthManager::Groups() const {
    std::lock_guard lock(mutex_);
    Statement statement(database_,
                        "SELECT name FROM dms_groups ORDER BY name COLLATE BINARY");
    std::vector<std::string> groups;
    while (statement.StepRow()) groups.push_back(ColumnText(statement.get(), 0));
    return groups;
}

std::vector<GroupAccount> AuthManager::ListGroupAccounts() const {
    std::lock_guard lock(mutex_);
    Statement statement(
        database_,
        "SELECT g.id,g.name,COUNT(ug.user_id) FROM dms_groups g "
        "LEFT JOIN user_groups ug ON ug.group_id=g.id "
        "GROUP BY g.id,g.name ORDER BY g.name COLLATE BINARY");
    std::vector<GroupAccount> groups;
    while (statement.StepRow()) {
        groups.push_back({sqlite3_column_int64(statement.get(), 0),
                          ColumnText(statement.get(), 1),
                          sqlite3_column_int64(statement.get(), 2)});
    }
    return groups;
}

void AuthManager::SyncPermissionGroups(
    const std::vector<std::string>& objects) {
    std::lock_guard lock(mutex_);
    Transaction transaction(database_);
    for (const auto& object : objects) {
        if (object.empty() || object == "@all") continue;
        Statement existing_user(
            database_, "SELECT 1 FROM users WHERE username=? LIMIT 1");
        existing_user.BindText(1, object);
        if (existing_user.StepRow()) continue;
        if (object.size() > 128 ||
            object.find_first_of(",\r\n") != std::string::npos) {
            std::cerr << "Ignoring invalid permission group name\n";
            continue;
        }
        Statement insert_group(
            database_, "INSERT OR IGNORE INTO dms_groups(name) VALUES(?)");
        insert_group.BindText(1, object);
        insert_group.StepDone();
    }
    transaction.Commit();
}

std::int64_t AuthManager::CreateGroup(const std::string& name) {
    ValidateGroupName(name);
    std::lock_guard lock(mutex_);
    if (std::filesystem::exists(
            permissions_file_.parent_path() / "user-acl-transaction.json")) {
        throw std::runtime_error("Account ACL transaction requires recovery");
    }
    Statement user_collision(
        database_, "SELECT 1 FROM users WHERE username=? LIMIT 1");
    user_collision.BindText(1, name);
    if (user_collision.StepRow()) {
        throw std::domain_error("Group name conflicts with an existing user");
    }
    Statement group_collision(
        database_, "SELECT 1 FROM dms_groups WHERE name=? LIMIT 1");
    group_collision.BindText(1, name);
    if (group_collision.StepRow()) throw std::domain_error("Group already exists");

    Transaction transaction(database_);
    Statement insert(database_, "INSERT INTO dms_groups(name) VALUES(?)");
    insert.BindText(1, name);
    insert.StepDone();
    const auto id = sqlite3_last_insert_rowid(database_);
    transaction.Commit();
    return id;
}

void AuthManager::RenameGroup(std::int64_t id, const std::string& name) {
    ValidateGroupName(name);
    std::lock_guard lock(mutex_);
    if (std::filesystem::exists(
            permissions_file_.parent_path() / "user-acl-transaction.json")) {
        throw std::runtime_error("Account ACL transaction requires recovery");
    }
    const auto old_name = GetGroupName(id);
    if (old_name.empty()) throw std::domain_error("Group not found");
    if (old_name == name) return;

    Statement user_collision(
        database_, "SELECT 1 FROM users WHERE username=? LIMIT 1");
    user_collision.BindText(1, name);
    if (user_collision.StepRow()) {
        throw std::domain_error("Group name conflicts with an existing user");
    }
    Statement group_collision(
        database_, "SELECT 1 FROM dms_groups WHERE name=? AND id<>? LIMIT 1");
    group_collision.BindText(1, name);
    group_collision.BindInt64(2, id);
    if (group_collision.StepRow()) throw std::domain_error("Group already exists");

    const bool acl_mutation =
        PreparePermissionMutation(old_name, name, id, true);
    try {
        Transaction transaction(database_);
        Statement update(database_, "UPDATE dms_groups SET name=? WHERE id=?");
        update.BindText(1, name);
        update.BindInt64(2, id);
        update.StepDone();
        if (sqlite3_changes(database_) != 1) {
            throw std::domain_error("Group not found");
        }
        transaction.Commit();
        if (acl_mutation) FinishPermissionMutation();
    } catch (...) {
        const auto failure = std::current_exception();
        if (acl_mutation &&
            std::filesystem::exists(permissions_file_.parent_path() /
                                    "user-acl-transaction.json")) {
            RecoverPermissionMutation();
            if (GetGroupName(id) == name) return;
        }
        std::rethrow_exception(failure);
    }
}

void AuthManager::DeleteGroup(std::int64_t id) {
    std::lock_guard lock(mutex_);
    if (std::filesystem::exists(
            permissions_file_.parent_path() / "user-acl-transaction.json")) {
        throw std::runtime_error("Account ACL transaction requires recovery");
    }
    const auto name = GetGroupName(id);
    if (name.empty()) throw std::domain_error("Group not found");
    Statement members(
        database_, "SELECT COUNT(*) FROM user_groups WHERE group_id=?");
    members.BindInt64(1, id);
    if (!members.StepRow() || sqlite3_column_int64(members.get(), 0) != 0) {
        throw std::domain_error("Group still has members");
    }

    CsvPermissionProvider permission_file(permissions_file_);
    (void)permission_file.ReadAdminSnapshot();
    const auto source = ReadFile(permissions_file_);
    if (RewritePermissionSubject(source, name, std::nullopt) != source) {
        throw std::domain_error(
            "Group still has permission rules; remove them before deleting");
    }

    Transaction transaction(database_);
    Statement remove(database_, "DELETE FROM dms_groups WHERE id=?");
    remove.BindInt64(1, id);
    remove.StepDone();
    if (sqlite3_changes(database_) != 1) {
        throw std::domain_error("Group not found");
    }
    transaction.Commit();
}

std::int64_t AuthManager::CreateUser(
    const std::string& user, const std::string& password,
    const std::vector<std::string>& groups, bool admin) {
    ValidateUserName(user);
    ValidatePassword(password);
    const auto salt = MakeRandomToken();
    const auto hash = HashPassword(password, salt);
    std::lock_guard lock(mutex_);
    if (std::filesystem::exists(
            permissions_file_.parent_path() / "user-acl-transaction.json")) {
        throw std::runtime_error("Account ACL transaction requires recovery");
    }
    Statement name_used(
        database_, "SELECT 1 FROM reserved_usernames WHERE username=?");
    name_used.BindText(1, user);
    if (name_used.StepRow()) {
        throw std::domain_error("Account conflict");
    }
    Statement group_name(
        database_, "SELECT 1 FROM dms_groups WHERE name=? LIMIT 1");
    group_name.BindText(1, user);
    if (group_name.StepRow()) {
        throw std::domain_error("Account conflict");
    }
    Transaction transaction(database_);
    Statement insert(
        database_,
        "INSERT INTO users(username,password_salt,password_hash,is_admin,"
        "is_enabled) VALUES(?,?,?,?,1)");
    insert.BindText(1, user);
    insert.BindText(2, salt);
    insert.BindText(3, hash);
    insert.BindInt(4, admin ? 1 : 0);
    insert.StepDone();
    const auto id = sqlite3_last_insert_rowid(database_);
    Statement reserve(database_,
                      "INSERT INTO reserved_usernames(username) VALUES(?)");
    reserve.BindText(1, user);
    reserve.StepDone();
    ReplaceGroupsLocked(id, groups);
    transaction.Commit();
    return id;
}

void AuthManager::ReplaceGroupsLocked(
    std::int64_t id, const std::vector<std::string>& groups) {
    std::set<std::string> unique_groups(groups.begin(), groups.end());
    if (unique_groups.size() != groups.size() || groups.size() > 128) {
        throw std::invalid_argument("Invalid or duplicate group membership");
    }
    Statement delete_groups(database_, "DELETE FROM user_groups WHERE user_id=?");
    delete_groups.BindInt64(1, id);
    delete_groups.StepDone();
    for (const auto& group : groups) {
        if (group.empty() || group.size() > 128 || group == "@all" ||
            group.find_first_of(",\r\n") != std::string::npos) {
            throw std::invalid_argument("Invalid group name");
        }
        Statement add(
            database_,
            "INSERT INTO user_groups(user_id,group_id) "
            "SELECT ?,id FROM dms_groups WHERE name=?");
        add.BindInt64(1, id);
        add.BindText(2, group);
        add.StepDone();
        if (sqlite3_changes(database_) != 1) {
            throw std::invalid_argument("Unknown group name");
        }
    }
}

std::vector<std::string> AuthManager::UpdateUser(
    std::int64_t id, const std::string& user,
    const std::vector<std::string>& groups, bool admin, bool enabled) {
    ValidateUserName(user);
    std::lock_guard lock(mutex_);
    if (std::filesystem::exists(
            permissions_file_.parent_path() / "user-acl-transaction.json")) {
        throw std::runtime_error("Account ACL transaction requires recovery");
    }
    const auto current = GetUserById(id);
    if (current.user.empty()) throw std::domain_error("User not found");
    const bool changed_identity = current.user != user;
    if (current.admin && current.enabled && (!admin || !enabled)) {
        Statement count(database_,
                        "SELECT COUNT(*) FROM users WHERE is_admin=1 "
                        "AND is_enabled=1");
        if (!count.StepRow() || sqlite3_column_int64(count.get(), 0) <= 1) {
            throw std::domain_error(
                "Cannot remove the last enabled administrator");
        }
    }
    bool acl_mutation = false;
    if (changed_identity) {
        Statement reserved(database_,
                           "SELECT 1 FROM reserved_usernames WHERE username=?");
        reserved.BindText(1, user);
        if (reserved.StepRow()) {
            throw std::domain_error("Account conflict");
        }
        Statement existing(
            database_, "SELECT 1 FROM users WHERE username=? AND id<>?");
        existing.BindText(1, user);
        existing.BindInt64(2, id);
        if (existing.StepRow()) {
            throw std::domain_error("Account conflict");
        }
        acl_mutation = PreparePermissionMutation(current.user, user, id);
    }

    try {
        Transaction transaction(database_);
        Statement update(
            database_,
            "UPDATE users SET username=?,is_admin=?,is_enabled=? WHERE id=?");
        update.BindText(1, user);
        update.BindInt(2, admin ? 1 : 0);
        update.BindInt(3, enabled ? 1 : 0);
        update.BindInt64(4, id);
        update.StepDone();
        if (sqlite3_changes(database_) != 1) {
            throw std::domain_error("User not found");
        }
        ReplaceGroupsLocked(id, groups);
        if (changed_identity) {
            Statement reserve(
                database_,
                "INSERT INTO reserved_usernames(username) VALUES(?)");
            reserve.BindText(1, user);
            reserve.StepDone();
        }
        transaction.Commit();
        if (acl_mutation) FinishPermissionMutation();
    } catch (...) {
        const auto failure = std::current_exception();
        if (acl_mutation &&
            std::filesystem::exists(permissions_file_.parent_path() /
                                    "user-acl-transaction.json")) {
            RecoverPermissionMutation();
            const auto recovered = GetUserById(id);
            if (recovered.user == user && recovered.groups == groups &&
                recovered.admin == admin && recovered.enabled == enabled) {
                std::vector<std::string> revoked;
                for (auto it = tokens_.begin(); it != tokens_.end();) {
                    if (it->second.user_id == id) {
                        revoked.push_back(it->first);
                        it = tokens_.erase(it);
                    } else {
                        ++it;
                    }
                }
                return revoked;
            }
        }
        std::rethrow_exception(failure);
    }
    std::vector<std::string> revoked;
    for (auto it = tokens_.begin(); it != tokens_.end();) {
        if (it->second.user_id == id) {
            revoked.push_back(it->first);
            it = tokens_.erase(it);
        } else {
            ++it;
        }
    }
    return revoked;
}

std::vector<std::string> AuthManager::ResetPassword(
    std::int64_t id, const std::string& password) {
    ValidatePassword(password);
    const auto salt = MakeRandomToken();
    const auto hash = HashPassword(password, salt);
    std::lock_guard lock(mutex_);
    if (std::filesystem::exists(
            permissions_file_.parent_path() / "user-acl-transaction.json")) {
        throw std::runtime_error("Account ACL transaction requires recovery");
    }
    Transaction transaction(database_);
    Statement update(
        database_,
        "UPDATE users SET password_salt=?,password_hash=? WHERE id=?");
    update.BindText(1, salt);
    update.BindText(2, hash);
    update.BindInt64(3, id);
    update.StepDone();
    if (sqlite3_changes(database_) != 1) {
        throw std::domain_error("User not found");
    }
    transaction.Commit();
    std::vector<std::string> revoked;
    for (auto it = tokens_.begin(); it != tokens_.end();) {
        if (it->second.user_id == id) {
            revoked.push_back(it->first);
            it = tokens_.erase(it);
        } else {
            ++it;
        }
    }
    return revoked;
}

std::vector<std::string> AuthManager::DeleteUser(std::int64_t id) {
    std::lock_guard lock(mutex_);
    const auto current = GetUserById(id);
    if (current.user.empty()) throw std::domain_error("User not found");
    if (current.admin && current.enabled) {
        Statement count(database_,
                        "SELECT COUNT(*) FROM users WHERE is_admin=1 "
                        "AND is_enabled=1");
        if (!count.StepRow() || sqlite3_column_int64(count.get(), 0) <= 1) {
            throw std::domain_error("Cannot remove the last enabled administrator");
        }
    }
    const bool acl_mutation =
        PreparePermissionMutation(current.user, std::nullopt, id);
    try {
        Transaction transaction(database_);
        Statement remove(database_, "DELETE FROM users WHERE id=?");
        remove.BindInt64(1, id);
        remove.StepDone();
        if (sqlite3_changes(database_) != 1) {
            throw std::domain_error("User not found");
        }
        transaction.Commit();
        if (acl_mutation) FinishPermissionMutation();
    } catch (...) {
        const auto failure = std::current_exception();
        if (acl_mutation &&
            std::filesystem::exists(permissions_file_.parent_path() /
                                    "user-acl-transaction.json")) {
            RecoverPermissionMutation();
            if (GetUserById(id).user.empty()) {
                std::vector<std::string> revoked;
                for (auto it = tokens_.begin(); it != tokens_.end();) {
                    if (it->second.user_id == id) {
                        revoked.push_back(it->first);
                        it = tokens_.erase(it);
                    } else {
                        ++it;
                    }
                }
                return revoked;
            }
        }
        std::rethrow_exception(failure);
    }
    std::vector<std::string> revoked;
    for (auto it = tokens_.begin(); it != tokens_.end();) {
        if (it->second.user_id == id) {
            revoked.push_back(it->first);
            it = tokens_.erase(it);
        } else {
            ++it;
        }
    }
    return revoked;
}

std::vector<std::string> AuthManager::Sweep() {
    std::vector<std::string> expired_tokens;
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(mutex_);
    for (auto it = tokens_.begin(); it != tokens_.end();) {
        if (now >= it->second.expire_at) {
            expired_tokens.push_back(it->first);
            it = tokens_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = failures_.begin(); it != failures_.end();) {
        if (now - it->second.last_failure >= std::chrono::minutes(30)) {
            it = failures_.erase(it);
        } else {
            ++it;
        }
    }
    return expired_tokens;
}

}  // namespace dms
