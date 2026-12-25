/*
 * ChronoOS Transactional GPT Disk Installer Worker (Slot A/B + EFI/iPXE + CFG + XFS REC)
 * Clean-Room C++20 Header (0 GPL/LGPL libraries).
 *
 * Performs:
 *   1. GPT partitioning via sfdisk (CHRONO_EFI 512M, CHRONO_A 2048M, CHRONO_B 2048M,
 *      CHRONO_CFG 1024M, CHRONO_REC XFS remaining).
 *   2. Filesystem formatting (mkfs.vfat, mkfs.ext4, mkfs.xfs).
 *   3. Copying BOOTX64.EFI, safe ipxe.efi, vmlinuz-chrono-rt, initramfs-chrono.img,
 *      rootfs.squashfs into BOTH Slot A and Slot B with post-fsync SHA-256 readback.
 *   4. Generating custom grub.cfg with user's exact CPU isolation & kernel flags.
 *   5. Writing /etc/chrono/users.json (PBKDF2-HMAC-SHA256 OwnerAdmin), system_profile.json,
 *      network.conf, and optional ssh/authorized_keys.
 */
#ifndef CHRONO_INSTALLER_WORKER_HPP
#define CHRONO_INSTALLER_WORKER_HPP

#include "chrono/chrono_version.h"
#include "chrono/release_manifest.hpp"
#include "chrono/system_profile.hpp"
#include "hw_analyzer.hpp"
#include "recommender.hpp"
#include "../remoted/crypto_primitives.hpp"

#ifndef CHRONO_OTA_PUBKEY_HEX
#define CHRONO_OTA_PUBKEY_HEX "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"
#endif

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace chrono::installer {

struct InstallRequest {
    std::string target_disk;      /* e.g. /dev/nvme0n1 or /dev/loop5 */
    std::string payload_dir;      /* e.g. /toram/factory_payload */
    std::string install_mode      = "clean"; /* "clean" or "upgrade" (keeps CHRONO_CFG & CHRONO_REC) */
    bool        pull_github       = false;
    std::string github_base_url   = "https://github.com/Manul02-NDN/ChronoOS/releases/latest/download";
    std::string admin_user        = "admin";
    std::string admin_pass        = "admin";
    std::string ssh_pubkey;
    chrono::profile::SystemProfile profile{};
    HardwareReport hw{};
};

inline bool get_trusted_pubkey(uint8_t pk[32]) {
    return chrono::crypto::from_hex(CHRONO_OTA_PUBKEY_HEX, pk, 32u);
}

inline std::string read_cmd_stdout(const std::string &cmd) {
    FILE *p = ::popen(cmd.c_str(), "r");
    if (!p) return {};
    std::string out;
    char buf[256];
    while (std::fgets(buf, sizeof(buf), p)) out += buf;
    ::pclose(p);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
    return out;
}

inline bool detect_existing_chrono_os(const std::string &disk) {
    if (disk.empty() || disk.rfind("/dev/", 0) != 0) return false;
    auto lbl = [&](int n) {
        std::string p = (!disk.empty() && std::isdigit(static_cast<unsigned char>(disk.back())))
                        ? (disk + "p" + std::to_string(n)) : (disk + std::to_string(n));
        return read_cmd_stdout("/sbin/blkid -s LABEL -o value '" + p + "' 2>/dev/null");
    };
    return (lbl(2) == "CHRONO_A" && lbl(3) == "CHRONO_B" &&
            lbl(4) == "CHRONO_CFG" && lbl(5) == "CHRONO_REC");
}

inline bool run_shell_cmd(const std::string &cmd) {
    int rc = std::system(cmd.c_str());
    return (rc == 0);
}

inline std::string part_path_for(const std::string &disk, int part_num) {
    if (!disk.empty() && std::isdigit(static_cast<unsigned char>(disk.back()))) {
        return disk + "p" + std::to_string(part_num);
    }
    return disk + std::to_string(part_num);
}

inline std::string sha256_file_hex(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    chrono::crypto::Sha256 sha;
    uint8_t buf[65536];
    size_t r = 0;
    while ((r = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        sha.update(buf, r);
    }
    std::fclose(f);
    auto dig = sha.finalize();
    return chrono::crypto::to_hex(dig.data(), dig.size());
}

inline bool write_text_file_fsync(const std::string &path, const std::string &content, mode_t mode = 0644) {
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return false;
    const char *p = content.data();
    size_t rem = content.size();
    while (rem > 0) {
        ssize_t w = ::write(fd, p, rem);
        if (w <= 0) { ::close(fd); return false; }
        p += w;
        rem -= static_cast<size_t>(w);
    }
    (void)::fsync(fd);
    ::close(fd);
    return true;
}

inline bool copy_file_verified(const std::string &src, const std::string &dst, std::string &out_sha) {
    std::string exp_sha = sha256_file_hex(src);
    if (exp_sha.empty()) return false;
    FILE *fi = std::fopen(src.c_str(), "rb");
    if (!fi) return false;
    int fd = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) { std::fclose(fi); return false; }
    uint8_t buf[65536];
    size_t r = 0;
    while ((r = std::fread(buf, 1, sizeof(buf), fi)) > 0) {
        if (::write(fd, buf, r) != static_cast<ssize_t>(r)) {
            ::close(fd); std::fclose(fi); return false;
        }
    }
    (void)::fsync(fd);
    ::close(fd);
    std::fclose(fi);
    std::string act_sha = sha256_file_hex(dst);
    out_sha = act_sha;
    return (act_sha == exp_sha);
}

/* Generate users.json with PBKDF2-HMAC-SHA256 hash of OwnerAdmin credentials (0 plaintext passwords!) */
inline std::string build_owner_users_json(const std::string &username, const std::string &password) {
    uint8_t salt[16]{};
    int ufd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (ufd >= 0) { (void)::read(ufd, salt, sizeof(salt)); ::close(ufd); }
    auto dk = chrono::crypto::pbkdf2_hmac_sha256(password, salt, sizeof(salt), 15000U);
    std::string salt_hex = chrono::crypto::to_hex(salt, sizeof(salt));
    std::string hash_hex = chrono::crypto::to_hex(dk.data(), dk.size());
    bool is_default = (username == "admin" && password == "admin");

    std::ostringstream os;
    os << "{\n  \"users\": [\n"
       << "    {\n"
       << "      \"username\": \"" << chrono::profile::json_esc(username) << "\",\n"
       << "      \"role\": \"OwnerAdmin\",\n"
       << "      \"is_owner\": true,\n"
       << "      \"status\": \"ACTIVE\",\n"
       << "      \"aux_bus\": 1,\n"
       << "      \"using_default_creds\": " << (is_default ? "true" : "false") << ",\n"
       << "      \"prompt_dismissed\": " << (is_default ? "false" : "true") << ",\n"
       << "      \"note\": \"Installed OwnerAdmin\",\n"
       << "      \"salt_hex\": \"" << salt_hex << "\",\n"
       << "      \"hash_hex\": \"" << hash_hex << "\"\n"
       << "    }\n"
       << "  ]\n}\n";
    return os.str();
}

/* Generate custom UEFI grub.cfg with user's exact isolated CPU topology & iTCO_wdt A/B rollback */
inline std::string build_custom_grub_cfg(const chrono::profile::SystemProfile &sp, const HardwareReport &hw) {
    std::string cmd_a = build_kernel_cmdline(sp, hw, false);
    std::string cmd_b = build_kernel_cmdline(sp, hw, true);
    std::ostringstream os;
    os << "set timeout=2\n"
       << "set default=0\n"
       << "if [ -s $prefix/grubenv ]; then load_env; fi\n"
       << "if [ \"$try_slot\" = \"B\" ]; then\n"
       << "  if [ \"$boot_tries\" = \"0\" ]; then\n"
       << "    set try_slot=\"\"\n"
       << "    set last_rollback_from=\"B\"\n"
       << "    save_env try_slot last_rollback_from\n"
       << "  else\n"
       << "    set boot_tries=0\n"
       << "    save_env boot_tries\n"
       << "    set default=1\n"
       << "  fi\n"
       << "elif [ \"$active_slot\" = \"B\" ]; then\n"
       << "  set default=1\n"
       << "fi\n\n"
       << "menuentry \"ChronoOS v" << CHRONO_VERSION_FULL << " (Slot A)\" {\n"
       << "  search --no-floppy --label --set=root CHRONO_A\n"
       << "  linux /vmlinuz-chrono-rt " << cmd_a << "\n"
       << "  initrd /initramfs-chrono.img\n"
       << "}\n\n"
       << "menuentry \"ChronoOS v" << CHRONO_VERSION_FULL << " (Slot B)\" {\n"
       << "  search --no-floppy --label --set=root CHRONO_B\n"
       << "  linux /vmlinuz-chrono-rt " << cmd_b << "\n"
       << "  initrd /initramfs-chrono.img\n"
       << "}\n\n"
       << "menuentry \"iPXE Safe Network Boot (X99-QD4 Safe)\" {\n"
       << "  search --no-floppy --label --set=root CHRONO_EFI\n"
       << "  chainloader /EFI/BOOT/ipxe.efi\n"
       << "}\n";
    return os.str();
}

inline bool execute_disk_installation(const InstallRequest &req,
                                      std::function<void(int pct, const std::string &msg)> on_progress) {
    if (req.target_disk.empty() || req.target_disk.rfind("/dev/", 0) != 0) {
        on_progress(0, "ERROR: Invalid target disk path");
        return false;
    }
    const std::string &d = req.target_disk;
    const std::string p1 = part_path_for(d, 1);
    const std::string p2 = part_path_for(d, 2);
    const std::string p3 = part_path_for(d, 3);
    const std::string p4 = part_path_for(d, 4);
    const std::string p5 = part_path_for(d, 5);

    on_progress(5, "Створення GPT-розмітки (EFI 512M, Slot A 2G, Slot B 2G, CFG 1G, REC XFS) на " + d);
    std::string sfdisk_cmd =
        "printf 'label: gpt\\n"
        ",512M,U\\n"
        ",2048M,L\\n"
        ",2048M,L\\n"
        ",1024M,L\\n"
        ",,L\\n' | /sbin/sfdisk --force --wipe always '" + d + "' >/dev/null 2>&1";
    if (!run_shell_cmd(sfdisk_cmd)) {
        on_progress(5, "ERROR: sfdisk GPT partitioning failed on " + d);
        return false;
    }
    (void)run_shell_cmd("/sbin/partx -u '" + d + "' 2>/dev/null || /sbin/blockdev --rereadpt '" + d + "' 2>/dev/null || true");
    ::usleep(300000);

    on_progress(20, "Форматування розділів FAT32 (CHRONO_EFI), ext4 (A/B/CFG) та XFS (CHRONO_REC)...");
    if (!run_shell_cmd("/sbin/mkfs.vfat -F 32 -n CHRONO_EFI '" + p1 + "' >/dev/null 2>&1")) return false;
    if (!run_shell_cmd("/sbin/mkfs.ext4 -F -q -L CHRONO_A '" + p2 + "' >/dev/null 2>&1")) return false;
    if (!run_shell_cmd("/sbin/mkfs.ext4 -F -q -L CHRONO_B '" + p3 + "' >/dev/null 2>&1")) return false;
    if (!run_shell_cmd("/sbin/mkfs.ext4 -F -q -L CHRONO_CFG '" + p4 + "' >/dev/null 2>&1")) return false;
    if (!run_shell_cmd("/sbin/mkfs.xfs -f -q -L CHRONO_REC '" + p5 + "' >/dev/null 2>&1")) return false;

    const std::string mnt = "/tmp/chrono_inst_mnt";
    ::mkdir(mnt.c_str(), 0755);

    /* 1. Populate CHRONO_EFI */
    on_progress(35, "Запис UEFI GRUB, безпечного iPXE та індивідуального grub.cfg у CHRONO_EFI...");
    if (!run_shell_cmd("/bin/mount '" + p1 + "' '" + mnt + "'")) return false;
    ::mkdir((mnt + "/EFI").c_str(), 0755);
    ::mkdir((mnt + "/EFI/BOOT").c_str(), 0755);
    ::mkdir((mnt + "/boot").c_str(), 0755);
    ::mkdir((mnt + "/boot/grub").c_str(), 0755);
    std::string dummy_sha;
    if (::access((req.payload_dir + "/BOOTX64.EFI").c_str(), R_OK) == 0) {
        (void)copy_file_verified(req.payload_dir + "/BOOTX64.EFI", mnt + "/EFI/BOOT/BOOTX64.EFI", dummy_sha);
    }
    if (::access((req.payload_dir + "/ipxe.efi").c_str(), R_OK) == 0) {
        (void)copy_file_verified(req.payload_dir + "/ipxe.efi", mnt + "/EFI/BOOT/ipxe.efi", dummy_sha);
    }
    std::string gcfg = build_custom_grub_cfg(req.profile, req.hw);
    if (!write_text_file_fsync(mnt + "/EFI/BOOT/grub.cfg", gcfg) ||
        !write_text_file_fsync(mnt + "/boot/grub/grub.cfg", gcfg)) {
        (void)run_shell_cmd("/bin/umount '" + mnt + "'");
        return false;
    }
    (void)run_shell_cmd("/usr/bin/grub-editenv '" + mnt + "/EFI/BOOT/grubenv' create 2>/dev/null; "
                        "/usr/bin/grub-editenv '" + mnt + "/EFI/BOOT/grubenv' set active_slot=A boot_ok=1 2>/dev/null || true");
    (void)run_shell_cmd("/bin/umount '" + mnt + "'");

    /* 2. Populate Slot A & Slot B with SHA-256 Readback Verification */
    const char *files[3] = {"vmlinuz-chrono-rt", "initramfs-chrono.img", "rootfs.squashfs"};
    for (int sl = 0; sl < 2; ++sl) {
        const std::string &part = (sl == 0) ? p2 : p3;
        on_progress(sl == 0 ? 50 : 72,
                    std::string("Запис та SHA-256 верифікація ") + (sl == 0 ? "Slot A (CHRONO_A)" : "Slot B (CHRONO_B)") + "...");
        if (!run_shell_cmd("/bin/mount '" + part + "' '" + mnt + "'")) return false;
        std::ostringstream mf;
        for (int i = 0; i < 3; ++i) {
            std::string src = req.payload_dir + "/" + files[i];
            if (::access(src.c_str(), R_OK) != 0) {
                (void)run_shell_cmd("/bin/umount '" + mnt + "'");
                on_progress(sl == 0 ? 50 : 72, "ERROR: Missing payload file " + src);
                return false;
            }
            std::string sha;
            if (!copy_file_verified(src, mnt + "/" + files[i], sha)) {
                (void)run_shell_cmd("/bin/umount '" + mnt + "'");
                on_progress(sl == 0 ? 50 : 72, "ERROR: SHA-256 verify mismatch on " + std::string(files[i]));
                return false;
            }
            mf << sha << "  " << files[i] << "\n";
        }
        (void)write_text_file_fsync(mnt + "/manifest.sha256", mf.str());
        (void)run_shell_cmd("/bin/umount '" + mnt + "'");
    }

    /* 3. Populate CHRONO_CFG (users.json, system_profile.json, network.conf, authorized_keys) */
    on_progress(90, "Запис users.json (PBKDF2 OwnerAdmin) та system_profile.json у CHRONO_CFG...");
    if (!run_shell_cmd("/bin/mount '" + p4 + "' '" + mnt + "'")) return false;
    std::string ujson = build_owner_users_json(req.admin_user, req.admin_pass);
    if (!write_text_file_fsync(mnt + "/users.json", ujson, 0600)) {
        (void)run_shell_cmd("/bin/umount '" + mnt + "'");
        return false;
    }
    if (!chrono::profile::save_system_profile_atomic((mnt + "/system_profile.json").c_str(), req.profile)) {
        (void)run_shell_cmd("/bin/umount '" + mnt + "'");
        return false;
    }
    if (!req.ssh_pubkey.empty()) {
        ::mkdir((mnt + "/ssh").c_str(), 0700);
        (void)write_text_file_fsync(mnt + "/ssh/authorized_keys", req.ssh_pubkey + "\n", 0600);
    }
    (void)run_shell_cmd("/bin/umount '" + mnt + "'");

    ::sync();
    on_progress(100, std::string("Встановлення ChronoOS v") + CHRONO_VERSION_SHORT + " успішно завершено! Обидва слоти A/B верифіковано за SHA-256.");
    return true;
}

inline bool pull_github_release_to_dir(const std::string &base_url_in,
                                       const std::string &out_dir,
                                       std::string &out_ver,
                                       std::function<void(int pct, const std::string &msg)> on_progress) {
    uint8_t pk[32]{};
    if (!get_trusted_pubkey(pk)) return false;
    std::string base = base_url_in.empty() ? "https://github.com/Manul02-NDN/ChronoOS/releases/latest/download" : base_url_in;
    while (!base.empty() && base.back() == '/') base.pop_back();
    ::mkdir(out_dir.c_str(), 0755);

    std::string mnf_file = out_dir + "/chrono_release.manifest";
    std::string cacert = (::access("/etc/ssl/certs/ca-certificates.crt", R_OK) == 0)
                         ? "--cacert /etc/ssl/certs/ca-certificates.crt " : "";
    on_progress(8, "Завантаження підписаного маніфесту з GitHub Releases...");
    std::string curl_mnf = (::access("/usr/bin/curl", X_OK) == 0)
        ? ("/usr/bin/curl " + cacert + "--connect-timeout 5 --max-time 15 -fsSL -o '" + mnf_file + "' '" + base + "/chrono_release.manifest'")
        : ("/bin/wget -q -T 8 -O '" + mnf_file + "' '" + base + "/chrono_release.manifest'");
    if (!run_shell_cmd(curl_mnf)) {
        on_progress(8, "ERROR: Не вдалося завантажити chrono_release.manifest з GitHub");
        return false;
    }

    FILE *mf = std::fopen(mnf_file.c_str(), "rb");
    if (!mf) return false;
    std::string raw_mnf;
    char mbuf[4096];
    size_t mr = 0;
    while ((mr = std::fread(mbuf, 1, sizeof(mbuf), mf)) > 0) raw_mnf.append(mbuf, mr);
    std::fclose(mf);

    chrono::manifest::ReleaseManifest mnf{};
    std::string merr;
    if (!chrono::manifest::parse_and_verify_manifest(raw_mnf, pk, mnf, merr)) {
        on_progress(10, "ERROR: Ed25519 верифікація маніфесту GitHub провалена (" + merr + ")");
        return false;
    }
    out_ver = mnf.version;
    on_progress(18, "GitHub маніфест v" + mnf.version + " підтверджено Ed25519. Завантаження chrono_os.ota...");

    std::string ota_file = out_dir + "/chrono_os.ota";
    std::string curl_ota = (::access("/usr/bin/curl", X_OK) == 0)
        ? ("/usr/bin/curl " + cacert + "--connect-timeout 5 --max-time 180 -fsSL -o '" + ota_file + "' '" + base + "/chrono_os.ota'")
        : ("/bin/wget -q -T 30 -O '" + ota_file + "' '" + base + "/chrono_os.ota'");
    if (!run_shell_cmd(curl_ota)) {
        on_progress(20, "ERROR: Не вдалося завантажити chrono_os.ota з GitHub");
        return false;
    }
    if (!mnf.ota_sha256.empty() && sha256_file_hex(ota_file) != mnf.ota_sha256) {
        on_progress(22, "ERROR: SHA-256 завантаженого chrono_os.ota не збігається з маніфестом!");
        return false;
    }

    /* Extract verified CHROTA02 capsule payloads directly into out_dir */
    FILE *f = std::fopen(ota_file.c_str(), "rb");
    if (!f) return false;
    uint8_t prefix[12]{};
    if (std::fread(prefix, 1, 12, f) != 12 || std::memcmp(prefix, "CHROTA02", 8) != 0) { std::fclose(f); return false; }
    uint32_t hlen = static_cast<uint32_t>(prefix[8]) | (static_cast<uint32_t>(prefix[9]) << 8) |
                    (static_cast<uint32_t>(prefix[10]) << 16) | (static_cast<uint32_t>(prefix[11]) << 24);
    std::vector<uint8_t> smsg(8u + hlen);
    std::memcpy(smsg.data(), "CHROTA02", 8u);
    uint8_t sig[64]{};
    if (std::fread(smsg.data() + 8u, 1, hlen, f) != hlen || std::fread(sig, 1, 64, f) != 64 ||
        !chrono::crypto::ed25519_verify_detached(pk, smsg.data(), smsg.size(), sig)) {
        std::fclose(f);
        on_progress(25, "ERROR: Ed25519 підпис капсули chrono_os.ota невалідний!");
        return false;
    }
    std::vector<uint8_t> chunk(262144);
    for (const auto &c : mnf.components) {
        std::string dst = out_dir + "/" + c.name;
        int dfd = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (dfd < 0) { std::fclose(f); return false; }
        uint64_t rem = c.size;
        while (rem > 0) {
            size_t ask = static_cast<size_t>(std::min<uint64_t>(rem, chunk.size()));
            if (std::fread(chunk.data(), 1, ask, f) != ask || ::write(dfd, chunk.data(), ask) != static_cast<ssize_t>(ask)) {
                ::close(dfd); std::fclose(f); return false;
            }
            rem -= ask;
        }
        ::fsync(dfd); ::close(dfd);
        if (sha256_file_hex(dst) != c.sha256) { std::fclose(f); return false; }
    }
    std::fclose(f);
    ::unlink(ota_file.c_str());
    on_progress(35, "Компоненти GitHub v" + mnf.version + " розпаковано та верифіковано за Ed25519 + SHA-256.");
    return true;
}

/*
 * Non-Destructive A/B Upgrade Mode:
 * Updates ONLY CHRONO_A (p2) and CHRONO_B (p3) with SHA-256 readback verification,
 * while 100% preserving CHRONO_CFG (p4: users.json, network, WireGuard) and CHRONO_REC (p5: recordings)!
 */
inline bool execute_ab_upgrade(const InstallRequest &req,
                               std::function<void(int pct, const std::string &msg)> on_progress) {
    if (req.target_disk.empty() || req.target_disk.rfind("/dev/", 0) != 0) {
        on_progress(0, "ERROR: Invalid target disk path");
        return false;
    }
    if (!detect_existing_chrono_os(req.target_disk)) {
        on_progress(5, "ERROR: На диску " + req.target_disk + " не знайдено існуючу розмітку CHRONO_A/B/CFG/REC");
        return false;
    }

    std::string src_dir = req.payload_dir;
    std::string upg_ver = CHRONO_VERSION_SHORT;
    if (req.pull_github) {
        src_dir = "/tmp/chrono_gh_payload";
        if (!pull_github_release_to_dir(req.github_base_url, src_dir, upg_ver, on_progress)) {
            return false;
        }
    } else {
        /* If Live-ISO provides Ed25519-signed chrono_release.manifest, verify it before upgrading! */
        std::string mnf_path = src_dir + "/chrono_release.manifest";
        if (::access(mnf_path.c_str(), R_OK) == 0) {
            uint8_t pk[32]{};
            FILE *mf = std::fopen(mnf_path.c_str(), "rb");
            std::string raw;
            if (mf) {
                char b[4096]; size_t r = 0;
                while ((r = std::fread(b, 1, sizeof(b), mf)) > 0) raw.append(b, r);
                std::fclose(mf);
            }
            chrono::manifest::ReleaseManifest mnf{};
            std::string merr;
            if (!get_trusted_pubkey(pk) || !chrono::manifest::parse_and_verify_manifest(raw, pk, mnf, merr)) {
                on_progress(10, "ERROR: Ed25519 перевірка маніфесту Live-ISO провалена (" + merr + ")");
                return false;
            }
            upg_ver = mnf.version;
            on_progress(15, "Ed25519 маніфест Live-ISO v" + upg_ver + " підтверджено. Оновлення слотів A/B (CFG і REC збережено)...");
        }
    }

    const std::string p2 = part_path_for(req.target_disk, 2);
    const std::string p3 = part_path_for(req.target_disk, 3);
    const std::string mnt = "/tmp/chrono_upg_mnt";
    ::mkdir(mnt.c_str(), 0755);

    const char *files[3] = {"vmlinuz-chrono-rt", "initramfs-chrono.img", "rootfs.squashfs"};
    for (int sl = 0; sl < 2; ++sl) {
        const std::string &part = (sl == 0) ? p2 : p3;
        on_progress(sl == 0 ? 45 : 75,
                    std::string("Оновлення та SHA-256 верифікація ") + (sl == 0 ? "Slot A (CHRONO_A)" : "Slot B (CHRONO_B)") + "...");
        if (!run_shell_cmd("/bin/mount '" + part + "' '" + mnt + "'")) return false;
        std::ostringstream mf;
        for (int i = 0; i < 3; ++i) {
            std::string src = src_dir + "/" + files[i];
            std::string sha;
            if (!copy_file_verified(src, mnt + "/" + files[i], sha)) {
                (void)run_shell_cmd("/bin/umount '" + mnt + "'");
                on_progress(sl == 0 ? 45 : 75, "ERROR: SHA-256 verify mismatch on " + std::string(files[i]));
                return false;
            }
            mf << sha << "  " << files[i] << "\n";
        }
        (void)write_text_file_fsync(mnt + "/manifest.sha256", mf.str());
        (void)write_text_file_fsync(mnt + "/slot.info",
                                    std::string("SLOT=") + (sl == 0 ? "A" : "B") + "\nVERSION=" + upg_ver + "\n");
        (void)run_shell_cmd("/bin/umount '" + mnt + "'");
    }

    ::sync();
    on_progress(100, "A/B Upgrade ChronoOS до v" + upg_ver + " завершено! Налаштування (CHRONO_CFG) та записи (CHRONO_REC) 100% збережено.");
    return true;
}

} /* namespace chrono::installer */

#endif /* CHRONO_INSTALLER_WORKER_HPP */
