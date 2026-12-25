/*
 * ChronoOS Sovereign User Account & Role Request Store (/etc/chrono/users.json)
 * Clean-Room C++20 (0 GPL/LGPL). Uses PBKDF2-HMAC-SHA256 (16B random salt, 15,000 iters)
 * with constant-time comparison and atomic persistence (write tmp -> fsync -> rename).
 *
 * Hierarchy Invariant:
 *   - Default OwnerAdmin ('admin'/'admin', is_owner=true) is auto-bootstrapped if users.json
 *     does not exist, with non-blocking optional first-login credential change prompt.
 *   - Secondary Admins CANNOT delete, demote, or alter the password of any is_owner==true user,
 *     and ONLY OwnerAdmin (is_owner==true) may approve or create new Admin accounts.
 */
#pragma once

#include "crypto_primitives.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace chrono::auth {

enum class UserStatus : uint8_t {
    ACTIVE   = 0,
    PENDING  = 1,
    REJECTED = 2
};

struct UserRecord {
    std::string username;
    std::string role;            /* OwnerAdmin | Admin | Engineer | Talent | Observer */
    bool        is_owner            = false;
    uint8_t     aux_bus             = 0;     /* 1..16 for Talent */
    UserStatus  status              = UserStatus::ACTIVE;
    std::string requested_role;  /* For pending role-upgrade requests */
    uint8_t     requested_aux       = 0;
    std::string note;
    bool        using_default_creds = false;
    bool        prompt_dismissed    = false;
    std::string salt_hex;        /* 32 hex chars = 16 bytes */
    std::string hash_hex;        /* 64 hex chars = 32 bytes PBKDF2-HMAC-SHA256 */
    uint32_t    iterations          = 15000;
    uint64_t    created_unix        = 0;
};

struct ServiceTokenEntry {
    std::string name;
    std::string token;
};

class UserStore {
public:
    static constexpr size_t   kMaxPendingRequests = 64;
    static constexpr uint32_t kDefaultIterations  = 15000;

    bool load_or_bootstrap(const char *path = "/etc/chrono/users.json") {
        path_ = path;
        users_.clear();
        if (load_from_disk()) {
            /* Ensure at least one owner exists */
            bool has_owner = false;
            for (const auto &u : users_) {
                if (u.is_owner && u.status == UserStatus::ACTIVE) { has_owner = true; break; }
            }
            if (has_owner) return true;
        }
        /* Bootstrap default OwnerAdmin: admin / admin with optional first-login change prompt */
        UserRecord owner{};
        owner.username            = "admin";
        owner.role                = "OwnerAdmin";
        owner.is_owner            = true;
        owner.aux_bus             = 0;
        owner.status              = UserStatus::ACTIVE;
        owner.note                = "Default Owner Administrator";
        owner.using_default_creds = true;
        owner.prompt_dismissed    = false;
        owner.iterations          = kDefaultIterations;
        owner.created_unix        = static_cast<uint64_t>(std::time(nullptr));
        set_password_hash(owner, "admin");
        users_.push_back(std::move(owner));
        return save_atomic();
    }

    static bool valid_username(std::string_view u) noexcept {
        if (u.size() < 2 || u.size() > 32) return false;
        for (char c : u) {
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.')) {
                return false;
            }
        }
        return true;
    }

    static bool valid_role(std::string_view r) noexcept {
        return r == "OwnerAdmin" || r == "Admin" || r == "Engineer" || r == "Talent" || r == "Observer";
    }

    static bool fill_salt(uint8_t out[16]) noexcept {
        ssize_t r = ::getrandom(out, 16, 0);
        if (r == 16) return true;
        int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        r = ::read(fd, out, 16);
        ::close(fd);
        return r == 16;
    }

    static void set_password_hash(UserRecord &u, std::string_view password) {
        uint8_t salt[16]{};
        fill_salt(salt);
        u.iterations = kDefaultIterations;
        auto dk      = chrono::crypto::pbkdf2_hmac_sha256(password, salt, sizeof(salt), u.iterations);
        u.salt_hex   = chrono::crypto::to_hex(salt, sizeof(salt));
        u.hash_hex   = chrono::crypto::to_hex(dk.data(), dk.size());
    }

    static bool verify_password(const UserRecord &u, std::string_view password) noexcept {
        uint8_t salt[16]{};
        uint8_t expected[32]{};
        if (!chrono::crypto::from_hex(u.salt_hex, salt, sizeof(salt))) return false;
        if (!chrono::crypto::from_hex(u.hash_hex, expected, sizeof(expected))) return false;
        auto dk = chrono::crypto::pbkdf2_hmac_sha256(password, salt, sizeof(salt), u.iterations ? u.iterations : kDefaultIterations);
        return chrono::crypto::ct_memeq(dk.data(), expected, sizeof(expected));
    }

    UserRecord *find(std::string_view username) {
        for (auto &u : users_) {
            if (u.username == username) return &u;
        }
        return nullptr;
    }

    const UserRecord *find(std::string_view username) const {
        for (const auto &u : users_) {
            if (u.username == username) return &u;
        }
        return nullptr;
    }

    size_t pending_count() const noexcept {
        size_t n = 0;
        for (const auto &u : users_) {
            if (u.status == UserStatus::PENDING || !u.requested_role.empty()) ++n;
        }
        return n;
    }

    const std::vector<UserRecord> &all() const noexcept { return users_; }
    const std::vector<ServiceTokenEntry> &service_tokens() const noexcept { return service_tokens_; }

    void set_service_tokens(std::vector<ServiceTokenEntry> toks) {
        service_tokens_ = std::move(toks);
        (void)save_atomic();
    }

    bool add_user(const UserRecord &rec) {
        if (find(rec.username) != nullptr) return false;
        users_.push_back(rec);
        return save_atomic();
    }

    bool remove_user(std::string_view username) {
        for (auto it = users_.begin(); it != users_.end(); ++it) {
            if (it->username == username) {
                if (it->is_owner) return false; /* Hard Owner Protection */
                users_.erase(it);
                return save_atomic();
            }
        }
        return false;
    }

    bool save_atomic() const {
        if (path_.empty()) return false;
        std::ostringstream js;
        js << "{\"version\":2,\"kdf\":\"PBKDF2-HMAC-SHA256\",\"service_tokens\":{";
        for (size_t i = 0; i < service_tokens_.size(); ++i) {
            if (i > 0) js << ",";
            js << "\"" << esc(service_tokens_[i].name) << "\":\"" << esc(service_tokens_[i].token) << "\"";
        }
        js << "},\"users\":[\n";
        for (size_t i = 0; i < users_.size(); ++i) {
            const auto &u = users_[i];
            if (i > 0) js << ",\n";
            js << "  {\"username\":\"" << esc(u.username)
               << "\",\"role\":\"" << esc(u.role)
               << "\",\"is_owner\":" << (u.is_owner ? 1 : 0)
               << ",\"aux_bus\":" << static_cast<unsigned>(u.aux_bus)
               << ",\"status\":" << static_cast<unsigned>(u.status)
               << ",\"requested_role\":\"" << esc(u.requested_role)
               << "\",\"requested_aux\":" << static_cast<unsigned>(u.requested_aux)
               << ",\"note\":\"" << esc(u.note)
               << "\",\"using_default_creds\":" << (u.using_default_creds ? 1 : 0)
               << ",\"prompt_dismissed\":" << (u.prompt_dismissed ? 1 : 0)
               << ",\"salt_hex\":\"" << u.salt_hex
               << "\",\"hash_hex\":\"" << u.hash_hex
               << "\",\"iterations\":" << u.iterations
               << ",\"created_unix\":" << u.created_unix << "}";
        }
        js << "\n]}\n";
        std::string data = js.str();
        std::string tmp  = path_ + ".tmp";
        int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) return false;
        ::fchmod(fd, 0600);
        ssize_t w = ::write(fd, data.data(), data.size());
        bool ok   = (w == static_cast<ssize_t>(data.size()));
        if (ok) (void)::fsync(fd);
        ::close(fd);
        if (!ok) { ::unlink(tmp.c_str()); return false; }
        return ::rename(tmp.c_str(), path_.c_str()) == 0;
    }

private:
    static std::string esc(std::string_view s) {
        std::string out;
        out.reserve(s.size() + 4);
        for (char c : s) {
            if (c == '"' || c == '\\') out.push_back('\\');
            if (static_cast<unsigned char>(c) >= 0x20) out.push_back(c);
        }
        return out;
    }

    static bool get_str(std::string_view obj, std::string_view key, std::string &out) {
        std::string pat = "\"" + std::string(key) + "\":\"";
        size_t p = obj.find(pat);
        if (p == std::string_view::npos) return false;
        p += pat.size();
        out.clear();
        while (p < obj.size() && obj[p] != '"') {
            if (obj[p] == '\\' && p + 1 < obj.size()) ++p;
            out.push_back(obj[p++]);
        }
        return p < obj.size();
    }

    static uint64_t get_u64(std::string_view obj, std::string_view key, uint64_t def = 0) {
        std::string pat = "\"" + std::string(key) + "\":";
        size_t p = obj.find(pat);
        if (p == std::string_view::npos) return def;
        p += pat.size();
        return std::strtoull(std::string(obj.substr(p, 24)).c_str(), nullptr, 10);
    }

    bool load_from_disk() {
        int fd = ::open(path_.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) return false;
        std::string buf;
        char tmp[4096];
        for (;;) {
            ssize_t r = ::read(fd, tmp, sizeof(tmp));
            if (r <= 0) break;
            buf.append(tmp, static_cast<size_t>(r));
            if (buf.size() > 512 * 1024) break;
        }
        ::close(fd);
        size_t arr = buf.find("\"users\":[");
        if (arr == std::string::npos) return false;
        size_t pos = arr + 9;
        while (pos < buf.size()) {
            size_t o1 = buf.find('{', pos);
            if (o1 == std::string::npos) break;
            size_t o2 = buf.find('}', o1);
            if (o2 == std::string::npos) break;
            std::string_view obj(buf.data() + o1, o2 - o1 + 1);
            UserRecord u{};
            if (get_str(obj, "username", u.username) &&
                get_str(obj, "role", u.role) &&
                get_str(obj, "salt_hex", u.salt_hex) &&
                get_str(obj, "hash_hex", u.hash_hex)) {
                u.is_owner            = (get_u64(obj, "is_owner", 0) != 0);
                u.aux_bus             = static_cast<uint8_t>(get_u64(obj, "aux_bus", 0));
                u.status              = static_cast<UserStatus>(get_u64(obj, "status", 0));
                get_str(obj, "requested_role", u.requested_role);
                u.requested_aux       = static_cast<uint8_t>(get_u64(obj, "requested_aux", 0));
                get_str(obj, "note", u.note);
                u.using_default_creds = (get_u64(obj, "using_default_creds", 0) != 0);
                u.prompt_dismissed    = (get_u64(obj, "prompt_dismissed", 0) != 0);
                u.iterations          = static_cast<uint32_t>(get_u64(obj, "iterations", kDefaultIterations));
                u.created_unix        = get_u64(obj, "created_unix", 0);
                users_.push_back(std::move(u));
            }
            pos = o2 + 1;
        }
        return !users_.empty();
    }

    std::string                    path_;
    std::vector<UserRecord>        users_;
    std::vector<ServiceTokenEntry> service_tokens_;
};

} /* namespace chrono::auth */
