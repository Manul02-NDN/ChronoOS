/*
 * ChronoOS Studio Tandem CLI Bridge (chrono_tandem_cli)
 * Connects native BroadcastDAW DSP + ULAC-256 v3 on Windows/Linux to ChronoOS Xeon Appliance.
 */
#include "chrono_tandem_client.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

int main(int argc, char **argv) {
    chrono::tandem::TandemConfig cfg{};
    std::string mode = "tandem";

    for (int i = 1; i < argc; ++i) {
        std::string a(argv[i]);
        auto next_val = [&]() -> std::string {
            return (i + 1 < argc) ? std::string(argv[++i]) : std::string{};
        };
        if (a == "--mode")         mode = next_val();
        else if (a == "--server")  cfg.server_ip = next_val();
        else if (a == "--local")   cfg.local_ip = next_val();
        else if (a == "--token")   cfg.bearer_token = next_val();
        else if (a == "--ms")      cfg.duration_ms = static_cast<uint32_t>(std::strtoul(next_val().c_str(), nullptr, 10));
        else if (a == "--dsp-ch")  cfg.studio_dsp_ch = static_cast<uint32_t>(std::strtoul(next_val().c_str(), nullptr, 10));
        else if (a == "--dual")    cfg.dual_path = true;
        else if (a == "--tieline") cfg.enable_tie_line = true;
        else if (a == "--comp")    cfg.verify_comp = true;
        else if (a == "--aux")     cfg.iem_aux_bus = static_cast<uint32_t>(std::strtoul(next_val().c_str(), nullptr, 10));
        else if (a == "--iem-n")   cfg.iem_frame_n = static_cast<uint32_t>(std::strtoul(next_val().c_str(), nullptr, 10));
        else if (a == "--loss")    cfg.sim_loss_pct = std::atof(next_val().c_str());
    }

    chrono::tandem::ChronoTandemClient cli;
    chrono::tandem::TandemReport rep{};
    if (mode == "iem")           rep = cli.run_iem_session(cfg);
    else if (mode == "smpte")    rep = cli.run_smpte_session(cfg);
    else if (mode == "linkwait") rep = cli.run_linkwait_session(cfg);
    else                         rep = cli.run_tandem_session(cfg);

    std::printf(
        "{\"ok\":%s,\"mode\":\"%s\",\"rx_packets_a\":%llu,\"rx_packets_b\":%llu,"
        "\"rx_dedup_dropped\":%llu,\"rx_frames\":%llu,\"tx_return_frames\":%llu,"
        "\"tx_return_packets\":%llu,\"manifest_packets\":%llu,\"manifest_last_rev\":%u,"
        "\"unity_max_err\":%d,\"lost_frames\":%llu,\"xruns\":%llu,"
        "\"comp_rms_min_db\":%.3f,\"comp_rms_max_db\":%.3f,\"comp_delta_db\":%.4f,"
        "\"last_preamp_db\":%.2f,\"last_comp_db\":%.2f,"
        "\"iem_rx_packets\":%llu,\"iem_sim_dropped\":%llu,\"iem_twintail_recovered\":%llu,"
        "\"iem_unrecovered_gaps\":%llu,\"iem_decoded_samples\":%llu,"
        "\"link_lost_seen\":%s,\"link_relocked\":%s,\"link_downtime_sec\":%.2f,"
        "\"post_relock_frames\":%llu,\"post_relock_max_err\":%d}\n",
        rep.ok ? "true" : "false", mode.c_str(),
        static_cast<unsigned long long>(rep.rx_packets_a),
        static_cast<unsigned long long>(rep.rx_packets_b),
        static_cast<unsigned long long>(rep.rx_dedup_dropped),
        static_cast<unsigned long long>(rep.rx_frames),
        static_cast<unsigned long long>(rep.tx_return_frames),
        static_cast<unsigned long long>(rep.tx_return_packets),
        static_cast<unsigned long long>(rep.manifest_packets),
        rep.manifest_last_rev,
        rep.unity_max_err,
        static_cast<unsigned long long>(rep.lost_frames),
        static_cast<unsigned long long>(rep.xruns),
        rep.comp_rms_min_db, rep.comp_rms_max_db, rep.comp_delta_db,
        rep.last_preamp_db, rep.last_comp_db,
        static_cast<unsigned long long>(rep.iem_rx_packets),
        static_cast<unsigned long long>(rep.iem_sim_dropped),
        static_cast<unsigned long long>(rep.iem_twintail_recovered),
        static_cast<unsigned long long>(rep.iem_unrecovered_gaps),
        static_cast<unsigned long long>(rep.iem_decoded_samples),
        rep.link_lost_seen ? "true" : "false",
        rep.link_relocked ? "true" : "false",
        rep.link_downtime_sec,
        static_cast<unsigned long long>(rep.post_relock_frames),
        rep.post_relock_max_err);
    return rep.ok ? 0 : 1;
}
