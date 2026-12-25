/*
 * test_server_bg_auto_updater — ChronoOS v1.6.1 Background Updater Certification Test:
 *   a) Offline LAN -> silent OFFLINE_IDLE (0 errors, prompt_visible=false)
 *   b) Valid Ed25519 manifest v9.9.9 -> prompt_visible=true for OwnerAdmin/Admin,
 *      false for Observer/Talent, false when ON AIR or RF64 recording
 *   c) Later (session dismiss) & Skip v9.9.9 -> hides v9.9.9, re-appears on v9.9.10
 *   d) Tampered Ed25519 signature -> TAMPER_REJECTED, prompt_visible=false
 */
#include "chrono/server_bg_updater.hpp"
#include "../src/remoted/crypto_primitives.hpp"

#include <cstdio>
#include <cstring>

static std::string make_signed_manifest(const char *ver, const uint8_t seed[32], const uint8_t pk[32]) {
    std::string pk_hex = chrono::crypto::to_hex(pk, 32);
    std::string core = std::string("{\"format\":\"CHRMNF01\",\"version\":\"") + ver +
                       "\",\"version_full\":\"" + ver + "-test\",\"ota_filename\":\"chrono_os.ota\","
                       "\"ota_size\":1024,\"ota_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\","
                       "\"signer_pubkey\":\"" + pk_hex + "\",\"components\":["
                       "{\"name\":\"vmlinuz-chrono-rt\",\"size\":1024,\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"},"
                       "{\"name\":\"initramfs-chrono.cpio.zst\",\"size\":1024,\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"},"
                       "{\"name\":\"rootfs.squashfs\",\"size\":1024,\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}]}";
    std::string msg = std::string("CHRMNF01") + core;
    uint8_t sig[64]{};
    chrono::crypto::ed25519_sign_detached(seed, pk, reinterpret_cast<const uint8_t *>(msg.data()), msg.size(), sig);
    std::string sig_hex = chrono::crypto::to_hex(sig, 64);
    /* insert ed25519_sig_hex before closing brace */
    return core.substr(0, core.size() - 1) + ",\"ed25519_sig_hex\":\"" + sig_hex + "\"}";
}

int main() {
    int fails = 0;
    const std::string prefs_file = "/tmp/test_chrono_update_prefs.json";
    std::remove(prefs_file.c_str());

    /* Deterministic test Ed25519 keypair */
    uint8_t seed[32];
    for (uint8_t i = 0; i < 32; ++i) seed[i] = static_cast<uint8_t>(0x33u + i);
    uint8_t pk[32]{};
    chrono::crypto::ed25519_public_from_seed(seed, pk);

    chrono::updater::ServerBgUpdater upd(prefs_file);

    /* a) Offline LAN -> silent OFFLINE_IDLE */
    upd.process_fetched_manifest(false, "", pk, "1.6.1", 1000u);
    auto s0 = upd.snapshot();
    if (s0.bg_state != "OFFLINE_IDLE" || s0.prompt_visible(true, false, false)) {
        std::printf("FAIL offline mode\n"); ++fails;
    }

    /* b) Valid Ed25519 manifest v9.9.9 -> Admin sees prompt, Observer/ON AIR/RF64 do NOT */
    const std::string mf_999 = make_signed_manifest("9.9.9", seed, pk);
    if (!upd.process_fetched_manifest(true, mf_999, pk, "1.6.1", 2000u)) {
        std::printf("FAIL valid Ed25519 manifest rejected\n"); ++fails;
    }
    auto s1 = upd.snapshot();
    if (!s1.prompt_visible(true, false, false))  { std::printf("FAIL Admin prompt not visible\n"); ++fails; }
    if (s1.prompt_visible(false, false, false))  { std::printf("FAIL Observer/Talent saw Admin prompt\n"); ++fails; }
    if (s1.prompt_visible(true, true, false))    { std::printf("FAIL Prompt visible during ON AIR\n"); ++fails; }
    if (s1.prompt_visible(true, false, true))    { std::printf("FAIL Prompt visible during RF64 recording\n"); ++fails; }

    /* c) Later & Skip v9.9.9 -> hides v9.9.9, re-appears on v9.9.10 */
    upd.apply_pref_action("dismiss_later", "", true);
    if (upd.snapshot().prompt_visible(true, false, false)) { std::printf("FAIL Later did not hide prompt\n"); ++fails; }

    upd.apply_pref_action("skip_version", "9.9.9", true);
    chrono::updater::ServerBgUpdater upd2(prefs_file);
    upd2.load_prefs();
    upd2.process_fetched_manifest(true, mf_999, pk, "1.6.1", 3000u);
    if (upd2.snapshot().prompt_visible(true, false, false)) { std::printf("FAIL Skip v9.9.9 did not persist\n"); ++fails; }

    const std::string mf_9910 = make_signed_manifest("9.9.10", seed, pk);
    upd2.process_fetched_manifest(true, mf_9910, pk, "1.6.1", 4000u);
    if (!upd2.snapshot().prompt_visible(true, false, false)) { std::printf("FAIL v9.9.10 did not re-enable prompt\n"); ++fails; }

    /* d) Tampered Ed25519 signature -> rejected */
    std::string bad = mf_9910;
    bad[bad.size() - 5] = (bad[bad.size() - 5] == 'a') ? 'b' : 'a';
    if (upd2.process_fetched_manifest(true, bad, pk, "1.6.1", 5000u)) {
        std::printf("FAIL tampered manifest accepted\n"); ++fails;
    }
    if (upd2.snapshot().bg_state != "TAMPER_REJECTED" || upd2.snapshot().prompt_visible(true, false, false)) {
        std::printf("FAIL tampered manifest state wrong\n"); ++fails;
    }

    std::remove(prefs_file.c_str());
    std::printf("SERVER_BG_AUTO_UPDATER_TEST failures=%d\n", fails);
    return fails == 0 ? 0 : 1;
}
