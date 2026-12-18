// SPDX-License-Identifier: GPL-3.0-or-later
#include "dms/permission_provider.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <exception>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <system_error>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace dms {
namespace {

constexpr std::size_t kMaxPermissionFileBytes = 16 * 1024 * 1024;
constexpr std::size_t kMaxPermissionRules = 50000;

std::string Trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

using PermissionRule = CsvPermissionProvider::Rule;
using PermissionIndex = std::unordered_map<
    std::string,
    std::unordered_map<std::string, std::vector<PermissionRule>>>;

bool ParseBit(const std::vector<std::string>& fields, std::size_t index,
              std::size_t line_number) {
    if (fields[index] != "0" && fields[index] != "1") {
        throw std::runtime_error(
            "Invalid permission bit on permissions.csv line " +
            std::to_string(line_number));
    }
    return fields[index] == "1";
}

std::vector<PermissionRule> ParseAdminRules(const std::string& contents) {
    std::istringstream input(contents);
    std::vector<PermissionRule> rules;
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        const auto fields = ParseCsvRow(line);
        if (line_number == 1 && !fields.empty() && fields[0] == "路径") {
            continue;
        }
        if (fields.size() != 8 && fields.size() != 9 &&
            fields.size() != 10) {
            throw std::runtime_error(
                "permissions.csv line " + std::to_string(line_number) +
                " must contain 8, 9, or 10 columns");
        }
        const auto& raw_path = fields[0];
        const auto& object = fields[1];
        if (raw_path.find_first_of("\r\n") != std::string::npos ||
            object.empty() || object.size() > 128 ||
            object.find_first_of(",\r\n") != std::string::npos) {
            throw std::runtime_error(
                "Invalid path or permission object on permissions.csv line " +
                std::to_string(line_number));
        }
        PermissionRule rule;
        rule.directory = !raw_path.empty() && raw_path.back() == '/';
        rule.path = NormalizeLogicalPath(raw_path);
        rule.object = object;
        rule.read = ParseBit(fields, 2, line_number);
        rule.write = ParseBit(fields, 3, line_number);
        rule.remove = ParseBit(fields, 4, line_number);
        rule.add_version = ParseBit(fields, 5, line_number);
        rule.delete_version = ParseBit(fields, 6, line_number);
        if (fields[7] == "0") {
            rule.save_mode = SaveMode::OVERWRITE_LAST;
        } else if (fields[7] == "1") {
            rule.save_mode = SaveMode::CREATE_NEW;
        } else {
            throw std::runtime_error(
                "Invalid save mode on permissions.csv line " +
                std::to_string(line_number));
        }
        rule.upload = fields.size() >= 9 && ParseBit(fields, 8, line_number);
        rule.rename = fields.size() == 10 && ParseBit(fields, 9, line_number);
        rules.push_back(std::move(rule));
        if (rules.size() > kMaxPermissionRules) {
            throw std::runtime_error("permissions.csv contains too many rules");
        }
    }
    if (input.bad()) {
        throw std::runtime_error("Cannot read permissions.csv");
    }
    return rules;
}

void AddRule(PermissionIndex& index, PermissionRule rule) {
    index[rule.object][rule.path].push_back(std::move(rule));
}

PermissionIndex IndexRules(const std::vector<PermissionRule>& rules) {
    PermissionIndex index;
    for (const auto& rule : rules) AddRule(index, rule);
    return index;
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

std::string SerializeAdminRules(const std::vector<PermissionRule>& rules) {
    if (rules.size() > kMaxPermissionRules) {
        throw std::invalid_argument("Too many permission rules");
    }
    std::ostringstream output;
    output << "路径,对象(部门/用户),读,写,删,手动增版,手动删版,"
              "保存策略,上传,重命名/移动\n";
    for (const auto& rule : rules) {
        const auto normalized = NormalizeLogicalPath(rule.path);
        if (normalized.find_first_of("\r\n") != std::string::npos ||
            rule.object.empty() || rule.object.size() > 128 ||
            rule.object.find_first_of(",\r\n") != std::string::npos) {
            throw std::invalid_argument("Invalid permission rule path or object");
        }
        output << CsvField(normalized +
                           (rule.directory && normalized != "/" ? "/" : ""))
               << ',' << CsvField(rule.object)
               << ',' << (rule.read ? '1' : '0')
               << ',' << (rule.write ? '1' : '0')
               << ',' << (rule.remove ? '1' : '0')
               << ',' << (rule.add_version ? '1' : '0')
               << ',' << (rule.delete_version ? '1' : '0')
               << ',' << (rule.save_mode == SaveMode::CREATE_NEW ? '1' : '0')
               << ',' << (rule.upload ? '1' : '0')
               << ',' << (rule.rename ? '1' : '0') << '\n';
    }
    const auto serialized = output.str();
    if (serialized.size() > kMaxPermissionFileBytes) {
        throw std::invalid_argument("Permission rules exceed the file size limit");
    }
    (void)ParseAdminRules(serialized);
    return serialized;
}

std::string ReadPermissionFile(const std::filesystem::path& path) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (error || std::filesystem::is_symlink(status) ||
        !std::filesystem::is_regular_file(status)) {
        throw std::runtime_error("Permissions file is missing or unsafe");
    }
    if (std::filesystem::file_size(path) > kMaxPermissionFileBytes) {
        throw std::runtime_error("Permissions file exceeds its size limit");
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read permissions file");
    const std::string contents(std::istreambuf_iterator<char>(input), {});
    if (input.bad()) throw std::runtime_error("Cannot read permissions file");
    return contents;
}

std::string Sha256(const std::string& contents) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int length = 0;
    if (EVP_Digest(contents.data(), contents.size(), digest.data(), &length,
                   EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("Cannot calculate permissions revision");
    }
    std::ostringstream output;
    output << std::hex << std::setfill('0');
    for (unsigned int index = 0; index < length; ++index) {
        output << std::setw(2) << static_cast<unsigned int>(digest[index]);
    }
    return output.str();
}

void WritePrivateFile(const std::filesystem::path& path,
                      const std::string& contents) {
#ifndef _WIN32
    const int descriptor =
        ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC |
                                 O_NOFOLLOW,
               0600);
    if (descriptor < 0) {
        throw std::runtime_error("Cannot create protected permissions file: " +
                                 std::string(std::strerror(errno)));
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
            throw std::runtime_error(
                "Cannot write protected permissions file: " +
                std::string(std::strerror(error)));
        }
        offset += static_cast<std::size_t>(written);
    }
    if (::fsync(descriptor) != 0) {
        const int error = errno;
        ::close(descriptor);
        throw std::runtime_error("Cannot sync protected permissions file: " +
                                 std::string(std::strerror(error)));
    }
    if (::close(descriptor) != 0) {
        throw std::runtime_error("Cannot close protected permissions file: " +
                                 std::string(std::strerror(errno)));
    }
#else
    if (std::filesystem::exists(path)) {
        throw std::runtime_error("Protected permissions temporary already exists");
    }
    std::ofstream output(path, std::ios::binary | std::ios::out);
    if (!output) throw std::runtime_error("Cannot create permissions file");
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    output.flush();
    if (!output) throw std::runtime_error("Cannot write permissions file");
#endif
}

void SyncDirectory(const std::filesystem::path& directory) {
#ifndef _WIN32
    const int descriptor =
        ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor < 0) {
        throw std::runtime_error("Cannot open permissions directory for sync");
    }
    const int result = ::fsync(descriptor);
    const int error = errno;
    ::close(descriptor);
    if (result != 0) {
        throw std::runtime_error("Cannot sync permissions directory: " +
                                 std::string(std::strerror(error)));
    }
#else
    (void)directory;
#endif
}

void AtomicReplace(const std::filesystem::path& source,
                   const std::filesystem::path& target) {
    std::error_code error;
    std::filesystem::rename(source, target, error);
    if (error) {
        throw std::runtime_error("Cannot install permissions file: " +
                                 error.message());
    }
    SyncDirectory(target.parent_path());
}

void RemoveStaleTemporary(const std::filesystem::path& path) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (error == std::errc::no_such_file_or_directory ||
        status.type() == std::filesystem::file_type::not_found) {
        return;
    }
    if (error || std::filesystem::is_symlink(status) ||
        !std::filesystem::is_regular_file(status)) {
        throw std::runtime_error("Unsafe permissions temporary file");
    }
    if (!std::filesystem::remove(path, error) || error) {
        throw std::runtime_error("Cannot remove stale permissions temporary");
    }
}

}  // namespace

std::vector<std::string> ParseCsvRow(const std::string& row) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    for (std::size_t i = 0; i < row.size(); ++i) {
        const char ch = row[i];
        if (ch == '"') {
            if (quoted && i + 1 < row.size() && row[i + 1] == '"') {
                field.push_back('"');
                ++i;
            } else {
                quoted = !quoted;
            }
        } else if (ch == ',' && !quoted) {
            fields.push_back(Trim(std::move(field)));
            field.clear();
        } else {
            field.push_back(ch);
        }
    }
    if (quoted) {
        throw std::runtime_error("Malformed CSV row: unmatched quote");
    }
    fields.push_back(Trim(std::move(field)));
    return fields;
}

namespace {
// 非法 UTF-8 会让 nlohmann::json::dump() 抛 type_error.316，进而打穿审计线程。
// 在唯一的路径入口拒绝它，是最省事也最彻底的做法。
bool IsValidUtf8(std::string_view text) {
    std::size_t index = 0;
    while (index < text.size()) {
        const auto lead = static_cast<unsigned char>(text[index]);
        std::size_t continuation = 0;
        if (lead <= 0x7F) {
            ++index;
            continue;
        } else if ((lead & 0xE0) == 0xC0) {
            continuation = 1;
        } else if ((lead & 0xF0) == 0xE0) {
            continuation = 2;
        } else if ((lead & 0xF8) == 0xF0) {
            continuation = 3;
        } else {
            return false;
        }
        if (index + continuation >= text.size()) return false;
        for (std::size_t offset = 1; offset <= continuation; ++offset) {
            if ((static_cast<unsigned char>(text[index + offset]) & 0xC0) !=
                0x80) {
                return false;
            }
        }
        index += continuation + 1;
    }
    return true;
}
}  // namespace

std::string NormalizeLogicalPath(const std::string& path) {
    if (path.empty() || path.front() != '/' || path.find('\0') != std::string::npos) {
        throw std::invalid_argument("Logical path must begin with '/'");
    }
    if (path.size() > 4096) {
        throw std::invalid_argument("Logical path is too long");
    }
    if (!IsValidUtf8(path)) {
        throw std::invalid_argument("Logical path must be valid UTF-8");
    }
    std::string normalized;
    normalized.reserve(path.size());
    bool previous_slash = false;
    for (const char ch : path) {
        if (ch == '\\') {
            throw std::invalid_argument("Backslashes are not valid logical path separators");
        }
        if (ch == '/') {
            if (!previous_slash) {
                normalized.push_back(ch);
            }
            previous_slash = true;
        } else {
            previous_slash = false;
            normalized.push_back(ch);
        }
    }
    if (normalized.size() > 1 && normalized.back() == '/') {
        normalized.pop_back();
    }
    std::size_t start = 1;
    while (start <= normalized.size()) {
        const auto end = normalized.find('/', start);
        const auto part = normalized.substr(start, end == std::string::npos
                                                       ? std::string::npos
                                                       : end - start);
        if (part == "." || part == "..") {
            throw std::invalid_argument("Dot segments are not valid logical paths");
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return normalized;
}

bool NaturalLess(const std::string& left, const std::string& right) {
    std::size_t left_index = 0;
    std::size_t right_index = 0;
    while (left_index < left.size() && right_index < right.size()) {
        if (std::isdigit(static_cast<unsigned char>(left[left_index])) &&
            std::isdigit(static_cast<unsigned char>(right[right_index]))) {
            const auto left_start = left_index;
            const auto right_start = right_index;
            while (left_index < left.size() &&
                   std::isdigit(static_cast<unsigned char>(left[left_index]))) {
                ++left_index;
            }
            while (right_index < right.size() &&
                   std::isdigit(static_cast<unsigned char>(right[right_index]))) {
                ++right_index;
            }
            auto left_digits = std::string_view(left).substr(
                left_start, left_index - left_start);
            auto right_digits = std::string_view(right).substr(
                right_start, right_index - right_start);
            while (!left_digits.empty() && left_digits.front() == '0') {
                left_digits.remove_prefix(1);
            }
            while (!right_digits.empty() && right_digits.front() == '0') {
                right_digits.remove_prefix(1);
            }
            if (left_digits.size() != right_digits.size()) {
                return left_digits.size() < right_digits.size();
            }
            if (left_digits != right_digits) {
                return left_digits < right_digits;
            }
            continue;
        }
        if (left[left_index] != right[right_index]) {
            const auto left_char = static_cast<unsigned char>(left[left_index]);
            const auto right_char = static_cast<unsigned char>(right[right_index]);
            return left_char < right_char;
        }
        ++left_index;
        ++right_index;
    }
    return left.size() - left_index < right.size() - right_index;
}

CsvPermissionProvider::CsvPermissionProvider(std::filesystem::path file)
    : file_(std::move(file)) {
    Reload();
}

void CsvPermissionProvider::Reload() {
    std::ifstream input(file_);
    if (!input) {
        throw std::runtime_error("Cannot open permissions file: " + file_.string());
    }

    std::unordered_map<std::string,
                       std::unordered_map<std::string, std::vector<Rule>>> next;
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        if (line.empty()) {
            continue;
        }
        const auto fields = ParseCsvRow(line);
        if (line_number == 1 && !fields.empty() && fields[0] == "路径") {
            continue;
        }
        // 单行坏数据不能让整个文件（进而让服务启动）失败：跳过即等于不授权，是安全方向。
        try {
        if (fields.size() != 8 && fields.size() != 9 && fields.size() != 10) {
            throw std::runtime_error("permissions.csv line " +
                                     std::to_string(line_number) +
                                     " must contain 8, 9, or 10 columns");
        }
        const auto bit = [&fields, line_number](std::size_t index) {
            if (fields[index] != "0" && fields[index] != "1") {
                throw std::runtime_error("Invalid permission bit on permissions.csv line " +
                                         std::to_string(line_number));
            }
            return fields[index] == "1";
        };
        const auto raw_path = fields[0];
        const bool directory = !raw_path.empty() && raw_path.back() == '/';
        Rule rule;
        rule.path = NormalizeLogicalPath(raw_path);
        rule.object = fields[1];
        rule.directory = directory;
        rule.read = bit(2);
        rule.write = bit(3);
        rule.remove = bit(4);
        rule.add_version = bit(5);
        rule.delete_version = bit(6);
        rule.upload = fields.size() >= 9 ? bit(8) : false;
        rule.rename = fields.size() == 10 ? bit(9) : false;
        const auto mode = fields[7];
        if (mode == "0") {
            rule.save_mode = SaveMode::OVERWRITE_LAST;
        } else if (mode == "1") {
            rule.save_mode = SaveMode::CREATE_NEW;
        } else {
            throw std::runtime_error("Invalid save mode on permissions.csv line " +
                                     std::to_string(line_number));
        }
        if (rule.object.empty()) {
            throw std::runtime_error("Empty permission object on permissions.csv line " +
                                     std::to_string(line_number));
        }
        next[rule.object][rule.path].push_back(std::move(rule));
        } catch (const std::exception& error) {
            std::cerr << "Ignoring permissions.csv line " << line_number << ": "
                      << error.what() << '\n';
        }
    }

    const auto modified = std::filesystem::last_write_time(file_);
    {
        std::unique_lock lock(mutex_);
        rules_by_object_ = std::move(next);
        modified_ = modified;
    }
}

CsvPermissionProvider::AdminSnapshot
CsvPermissionProvider::ReadAdminSnapshot() const {
    std::lock_guard admin_lock(admin_mutex_);
    const auto contents = ReadPermissionFile(file_);
    return {ParseAdminRules(contents), Sha256(contents)};
}

CsvPermissionProvider::AdminSnapshot CsvPermissionProvider::ReplaceAdminRules(
    const std::string& expected_revision,
    const std::vector<Rule>& rules) {
    std::lock_guard admin_lock(admin_mutex_);
    const auto current = ReadPermissionFile(file_);
    if (Sha256(current) != expected_revision) {
        throw std::domain_error(
            "Permissions changed; refresh the list before saving");
    }
    (void)ParseAdminRules(current);
    const auto contents = SerializeAdminRules(rules);
    const auto normalized_rules = ParseAdminRules(contents);
    auto next_index = IndexRules(normalized_rules);

    const auto directory = file_.parent_path();
    const auto backup = directory / "permissions-admin-backup.csv";
    const auto backup_temp = directory / ".permissions-admin-backup.tmp";
    const auto update_temp = directory / ".permissions-admin-update.tmp";
    for (const auto& path : {backup_temp, update_temp}) {
        RemoveStaleTemporary(path);
    }

    try {
        WritePrivateFile(backup_temp, current);
        AtomicReplace(backup_temp, backup);
        WritePrivateFile(update_temp, contents);
        if (Sha256(ReadPermissionFile(file_)) != expected_revision) {
            throw std::domain_error(
                "Permissions changed; refresh the list before saving");
        }
        AtomicReplace(update_temp, file_);
    } catch (...) {
        const auto failure = std::current_exception();
        std::error_code ignored;
        std::filesystem::remove(backup_temp, ignored);
        std::filesystem::remove(update_temp, ignored);
        try {
            if (ReadPermissionFile(file_) == contents) {
                WritePrivateFile(update_temp, current);
                AtomicReplace(update_temp, file_);
            }
        } catch (const std::exception& error) {
            throw std::runtime_error(
                std::string("Permission update failed and rollback failed: ") +
                error.what());
        }
        std::rethrow_exception(failure);
    }

    const auto revision = Sha256(contents);
    {
        std::unique_lock lock(mutex_);
        rules_by_object_ = std::move(next_index);
    }
    return {normalized_rules, revision};
}

std::vector<std::string> CsvPermissionProvider::Objects() const {
    std::shared_lock lock(mutex_);
    std::vector<std::string> objects;
    objects.reserve(rules_by_object_.size());
    for (const auto& [object, rules] : rules_by_object_) {
        (void)rules;
        objects.push_back(object);
    }
    return objects;
}

PermissionResult CsvPermissionProvider::Check(
    const std::string& user,
    const std::vector<std::string>& groups,
    const std::string& path,
    Action action) {
    const auto normalized = NormalizeLogicalPath(path);
    const auto has_permission = [action](const Rule& rule) {
        switch (action) {
            case Action::READ: return rule.read;
            case Action::WRITE: return rule.write;
            case Action::UPLOAD: return rule.upload;
            case Action::DELETE: return rule.remove;
            case Action::ADD_VERSION: return rule.add_version;
            case Action::DEL_VERSION: return rule.delete_version;
            case Action::RENAME: return rule.rename;
        }
        return false;
    };

    std::shared_lock lock(mutex_);
    bool allowed = false;
    bool create_new = false;
    auto apply_object = [&](const std::string& object) {
        const auto object_rules = rules_by_object_.find(object);
        if (object_rules == rules_by_object_.end()) {
            return;
        }
        auto candidate = normalized;
        for (;;) {
            const auto path_rules = object_rules->second.find(candidate);
            if (path_rules != object_rules->second.end()) {
                bool matched = false;
                bool object_allowed = false;
                bool object_create_new = false;
                for (const auto& rule : path_rules->second) {
                    if (candidate != normalized && !rule.directory) {
                        continue;
                    }
                    matched = true;
                    object_allowed = object_allowed || has_permission(rule);
                    object_create_new = object_create_new ||
                        (rule.write && rule.save_mode == SaveMode::CREATE_NEW);
                }
                if (matched) {
                    allowed = allowed || object_allowed;
                    create_new = create_new || object_create_new;
                    return;
                }
            }
            if (candidate == "/") {
                return;
            }
            const auto separator = candidate.find_last_of('/');
            candidate = separator == 0 ? "/" : candidate.substr(0, separator);
        }
    };
    for (const auto& group : groups) {
        apply_object(group);
    }
    apply_object(user);
    apply_object("@all");
    return {allowed,
            create_new ? SaveMode::CREATE_NEW : SaveMode::OVERWRITE_LAST};
}

}  // namespace dms
