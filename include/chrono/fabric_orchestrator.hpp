/*
 * ChronoOS v1.6.0-fabric — Centralized LAN Audio Fabric Orchestrator & Route Compiler
 * Clean-room MIT C++20 header used by chrono_remoted (CPU 0-1) and test_chrono_fabric_orchestrator.
 *
 * Compiles cross-PC routes:
 *   - Same-PC (Node A == Node B): 0 network hops (local patchbay only)
 *   - Stagebox <-> PC: allocates 1 trunk lane + Xeon 512x512 crosspoint
 *   - PC A -> Xeon -> PC B: allocates transit trunk_tx on PC A + trunk_rx on PC B + Xeon matrix crosspoint
 *   - On removal: frees transit trunks back into Silent-Skip (0 bps)
 */
#ifndef CHRONO_FABRIC_ORCHESTRATOR_HPP
#define CHRONO_FABRIC_ORCHESTRATOR_HPP

#include "chrono/chrono_fabric.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace chrono::fabric {

struct NodeDevice {
    uint8_t     dev_id         = 0u;
    uint8_t     kind           = 0u;
    uint16_t    in_ch          = 0u;
    uint16_t    out_ch         = 0u;
    bool        is_attached    = false;
    bool        is_primary_out = false;
    double      peak_dbfs      = -120.0;
    std::string name;
    std::string backend;
};

struct MidiPortDesc {
    uint8_t     port_id   = 0u;
    bool        is_input  = true;
    bool        is_output = false;
    bool        is_synth  = false;
    std::string name;
};

struct MidiRouteSpec {
    uint32_t    route_id       = 0u;
    std::string src_node;
    uint8_t     src_port_id    = 0u;
    std::string dst_node;
    uint8_t     dst_port_id    = 0u;
    uint8_t     ch_filter      = 0u; /* 0 = Omni, 1..16 = specific MIDI channel */
    int32_t     offset_samples = 0;  /* -24000..+24000 (-+500 ms) */
    std::string label;
};

struct FabricNode {
    std::string               node_id;
    std::string               ip;
    bool                      is_stagebox    = false;
    bool                      allow_central  = true;
    uint64_t                  last_seen_unix = 0u;
    uint64_t                  last_seq_nonce = 0u;
    std::vector<NodeDevice>   devices;
    std::vector<MidiPortDesc> midi_ports;
};

struct CompiledRoute {
    uint32_t    route_id    = 0u;
    std::string src_node;
    uint8_t     src_dev_id  = 0u;
    uint16_t    src_ch      = 0u;
    std::string dst_node;
    uint8_t     dst_dev_id  = 0u;
    uint16_t    dst_ch      = 0u;
    int16_t     gain_db_x10 = 0;
    uint8_t     flags       = CHRONO_ROUTE_FLAG_ACTIVE;
    int16_t     trunk_tx_ch = -1; /* >=0 on src_node -> Xeon */
    int16_t     trunk_rx_ch = -1; /* >=0 on Xeon -> dst_node */
    std::string route_mode;       /* "SAME_PC", "STAGEBOX_LINK", "TRANSIT_PC_XEON_PC" */
    std::string label;
};

class FabricOrchestrator {
public:
    explicit FabricOrchestrator(std::string stagebox_id = "chrono-xeon")
        : stagebox_id_(std::move(stagebox_id)) {
        FabricNode sb{};
        sb.node_id = stagebox_id_;
        sb.ip = "127.0.0.1";
        sb.is_stagebox = true;
        sb.allow_central = true;
        sb.last_seen_unix = static_cast<uint64_t>(std::time(nullptr));
        sb.devices.push_back({ 0u, static_cast<uint8_t>(DeviceKind::PhysicalAlsa), 64u, 64u, true, true, -120.0, "Stagebox ALSA Direct MMAP", "alsa-mmap" });
        sb.devices.push_back({ 1u, static_cast<uint8_t>(DeviceKind::VirtualSystemShm), 256u, 256u, true, false, -120.0, "Virtual Soundcheck & 512x512 Matrix", "chrono-rt" });
        sb.devices.push_back({ 2u, static_cast<uint8_t>(DeviceKind::VirtualSystemShm), 0u, 32u, true, false, -120.0, "ChronoIEM Phone 1..16 (L/R)", "chrono-iem-wifi" });
        sb.midi_ports.push_back({ 0u, true,  true,  false, "Xeon USB-MIDI 0..15" });
        sb.midi_ports.push_back({ 1u, false, true,  true,  "Xeon 256-Voice ECC RAM Synth (Inst 1..16)" });
        sb.midi_ports.push_back({ 2u, true,  false, false, "Xeon Server SMF (.mid) Sequencer Out" });
        nodes_[sb.node_id] = std::move(sb);
    }

    void set_stagebox_ip(const std::string &ip) {
        if (ip.empty() || ip == "0.0.0.0") return;
        std::lock_guard<std::mutex> lk(m_);
        auto it = nodes_.find(stagebox_id_);
        if (it != nodes_.end()) {
            it->second.ip = ip;
            it->second.last_seen_unix = static_cast<uint64_t>(std::time(nullptr));
        }
    }

    void sync_stagebox_alsa_cards(const std::vector<NodeDevice> &extra_cards) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = nodes_.find(stagebox_id_);
        if (it == nodes_.end()) return;
        it->second.last_seen_unix = static_cast<uint64_t>(std::time(nullptr));
        /* Keep core devices 0, 1, 2 (ALSA MMAP, Virtual Soundcheck, ChronoIEM 1..16), append live USB/PCIe ALSA cards as dev_id 3+ */
        std::vector<NodeDevice> rebuilt;
        for (const auto &d : it->second.devices) {
            if (d.dev_id <= 2u) rebuilt.push_back(d);
        }
        uint8_t next_id = 3u;
        for (const auto &c : extra_cards) {
            if (next_id >= CHRONO_FABRIC_MAX_DEVS_PER_NODE) break;
            NodeDevice nd = c;
            nd.dev_id = next_id++;
            /* Preserve previous attach/primary state if same card name already existed */
            for (const auto &old : it->second.devices) {
                if (old.dev_id >= 3u && old.name == nd.name) {
                    nd.is_attached = old.is_attached;
                    nd.is_primary_out = old.is_primary_out;
                    break;
                }
            }
            rebuilt.push_back(std::move(nd));
        }
        it->second.devices = std::move(rebuilt);
    }

    bool upsert_node(const FabricNode &n) {
        std::lock_guard<std::mutex> lk(m_);
        if (nodes_.size() >= CHRONO_FABRIC_MAX_NODES && nodes_.find(n.node_id) == nodes_.end()) return false;
        FabricNode copy = n;
        if (copy.last_seen_unix == 0u) copy.last_seen_unix = static_cast<uint64_t>(std::time(nullptr));
        if (copy.node_id == stagebox_id_) copy.is_stagebox = true;
        bool changed = false;
        auto it = nodes_.find(copy.node_id);
        if (it != nodes_.end()) {
            copy.last_seq_nonce = it->second.last_seq_nonce;
            /* Preserve admin-toggled is_attached / is_primary_out per device when re-announcing */
            if (it->second.devices.size() != copy.devices.size() || it->second.ip != copy.ip) changed = true;
            for (auto &nd : copy.devices) {
                bool found_old = false;
                for (const auto &old : it->second.devices) {
                    if (old.dev_id == nd.dev_id && old.name == nd.name) {
                        nd.is_attached = old.is_attached;
                        nd.is_primary_out = old.is_primary_out;
                        found_old = true;
                        break;
                    }
                }
                if (!found_old) changed = true;
            }
        } else {
            changed = true;
        }
        nodes_[copy.node_id] = std::move(copy);
        return changed;
    }

    bool verify_cfab_nonce(const uint8_t *pkt, size_t len, const uint8_t *key32, bool require_hmac,
                           const std::string &node_id, CfabHeader &hdr_out) {
        if (!verify_cfab_packet(pkt, len, key32, require_hmac, hdr_out, nullptr)) return false;
        std::lock_guard<std::mutex> lk(m_);
        auto it = nodes_.find(node_id);
        if (it != nodes_.end()) {
            if (hdr_out.seq_nonce <= it->second.last_seq_nonce) return false; /* anti-replay */
            it->second.last_seq_nonce = hdr_out.seq_nonce;
            it->second.last_seen_unix = static_cast<uint64_t>(std::time(nullptr));
        }
        return true;
    }

    bool update_device_config(const std::string &node_id, uint8_t dev_id, bool is_primary_out, bool is_attached) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = nodes_.find(node_id);
        if (it == nodes_.end() || !it->second.allow_central) return false;
        bool found = false;
        for (auto &d : it->second.devices) {
            if (is_primary_out) d.is_primary_out = (d.dev_id == dev_id);
            if (d.dev_id == dev_id) {
                d.is_attached = is_attached;
                if (is_primary_out) d.is_primary_out = true;
                found = true;
            }
        }
        return found;
    }

    void set_loop_guard(bool on) {
        std::lock_guard<std::mutex> lk(m_);
        loop_guard_ = on;
    }

    bool loop_guard_enabled() const {
        std::lock_guard<std::mutex> lk(m_);
        return loop_guard_;
    }

    bool would_create_feedback_loop(const CompiledRoute &req) const {
        std::lock_guard<std::mutex> lk(m_);
        return would_create_feedback_loop_locked(req);
    }

    bool add_route(CompiledRoute req, CompiledRoute &out, bool force_override = false, bool *blocked_by_loop = nullptr) {
        std::lock_guard<std::mutex> lk(m_);
        if (blocked_by_loop) *blocked_by_loop = false;
        if (loop_guard_ && !force_override && would_create_feedback_loop_locked(req)) {
            if (blocked_by_loop) *blocked_by_loop = true;
            return false;
        }
        if (routes_.size() >= CHRONO_FABRIC_MAX_ROUTES) return false;
        req.route_id = next_route_id_++;
        req.trunk_tx_ch = -1;
        req.trunk_rx_ch = -1;

        if (req.src_node == req.dst_node) {
            req.route_mode = "SAME_PC";
        } else if (req.src_node == stagebox_id_ || req.dst_node == stagebox_id_) {
            req.route_mode = "STAGEBOX_LINK";
            if (req.src_node == stagebox_id_) {
                req.trunk_rx_ch = alloc_trunk_locked(rx_trunk_used_);
                if (req.trunk_rx_ch < 0) return false;
            } else {
                req.trunk_tx_ch = alloc_trunk_locked(tx_trunk_used_);
                if (req.trunk_tx_ch < 0) return false;
            }
        } else {
            req.route_mode = "TRANSIT_PC_XEON_PC";
            req.trunk_tx_ch = alloc_trunk_locked(tx_trunk_used_);
            req.trunk_rx_ch = alloc_trunk_locked(rx_trunk_used_);
            if (req.trunk_tx_ch < 0 || req.trunk_rx_ch < 0) {
                if (req.trunk_tx_ch >= 0) free_trunk_locked(tx_trunk_used_, req.trunk_tx_ch);
                if (req.trunk_rx_ch >= 0) free_trunk_locked(rx_trunk_used_, req.trunk_rx_ch);
                return false;
            }
        }
        routes_.push_back(req);
        out = req;
        return true;
    }

    bool update_route(uint32_t route_id, int16_t gain_db_x10, uint8_t flags) {
        std::lock_guard<std::mutex> lk(m_);
        for (auto &r : routes_) {
            if (r.route_id == route_id) {
                r.gain_db_x10 = gain_db_x10;
                r.flags = flags;
                return true;
            }
        }
        return false;
    }

    const std::string &stagebox_id() const noexcept { return stagebox_id_; }

    bool get_route(uint32_t route_id, CompiledRoute &out) const {
        std::lock_guard<std::mutex> lk(m_);
        for (const auto &r : routes_) {
            if (r.route_id == route_id) {
                out = r;
                return true;
            }
        }
        return false;
    }

    bool remove_route(uint32_t route_id) {
        std::lock_guard<std::mutex> lk(m_);
        for (size_t i = 0u; i < routes_.size(); ++i) {
            if (routes_[i].route_id == route_id) {
                if (routes_[i].trunk_tx_ch >= 0) free_trunk_locked(tx_trunk_used_, routes_[i].trunk_tx_ch);
                if (routes_[i].trunk_rx_ch >= 0) free_trunk_locked(rx_trunk_used_, routes_[i].trunk_rx_ch);
                routes_.erase(routes_.begin() + static_cast<std::ptrdiff_t>(i));
                return true;
            }
        }
        return false;
    }

    bool add_midi_route(MidiRouteSpec req, MidiRouteSpec &out) {
        std::lock_guard<std::mutex> lk(m_);
        if (midi_routes_.size() >= 256u) return false;
        req.route_id = next_midi_route_id_++;
        if (req.offset_samples < -24000) req.offset_samples = -24000;
        if (req.offset_samples >  24000) req.offset_samples =  24000;
        midi_routes_.push_back(req);
        out = req;
        return true;
    }

    bool remove_midi_route(uint32_t route_id) {
        std::lock_guard<std::mutex> lk(m_);
        for (size_t i = 0u; i < midi_routes_.size(); ++i) {
            if (midi_routes_[i].route_id == route_id) {
                midi_routes_.erase(midi_routes_.begin() + static_cast<std::ptrdiff_t>(i));
                return true;
            }
        }
        return false;
    }

    uint64_t trigger_midi_panic() {
        std::lock_guard<std::mutex> lk(m_);
        return ++midi_panic_count_;
    }

    uint32_t active_tx_trunks() const {
        std::lock_guard<std::mutex> lk(m_);
        uint32_t c = 0u;
        for (bool u : tx_trunk_used_) if (u) ++c;
        return c;
    }

    uint32_t active_rx_trunks() const {
        std::lock_guard<std::mutex> lk(m_);
        uint32_t c = 0u;
        for (bool u : rx_trunk_used_) if (u) ++c;
        return c;
    }

    bool save_scene_file(const std::string &path) const {
        std::string js = to_json();
        std::ofstream f(path + ".tmp", std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << js;
        f.close();
        std::remove(path.c_str());
        return std::rename((path + ".tmp").c_str(), path.c_str()) == 0;
    }

    bool load_scene_exists(const std::string &path) const {
        std::ifstream f(path, std::ios::binary);
        return static_cast<bool>(f);
    }

    std::string to_json(uint64_t cfab2_rx_pkts = 0u,
                        uint64_t cfab2_tx_pkts = 0u,
                        uint16_t cmon2_active_mask = 0u) const {
        std::lock_guard<std::mutex> lk(m_);
        auto esc = [](const std::string &s) {
            std::string o;
            for (char c : s) {
                if (c == '\\') o += "\\\\";
                else if (c == '"') o += "\\\"";
                else if (static_cast<unsigned char>(c) >= 0x20u) o.push_back(c);
            }
            return o;
        };
        const uint64_t now_u = static_cast<uint64_t>(std::time(nullptr));
        uint32_t online_cnt = 0u;
        for (const auto &kv : nodes_) {
            const auto &n = kv.second;
            const bool is_on = n.is_stagebox || (now_u <= n.last_seen_unix + CHRONO_FABRIC_TTL_SEC);
            if (is_on) ++online_cnt;
        }
        std::ostringstream ss;
        ss << "{\"ok\":true,\"stagebox_id\":\"" << esc(stagebox_id_)
           << "\",\"protocol\":\"CFAB2\",\"cfab2_ctrl_port\":" << CHRONO_PORT_FABRIC_V2_CTRL
           << ",\"cfab2_trunk_port\":" << CHRONO_PORT_FABRIC_V2_TRUNK
           << ",\"cfab2_rx_pkts\":" << cfab2_rx_pkts
           << ",\"cfab2_tx_pkts\":" << cfab2_tx_pkts
           << ",\"cmon2_audio_port\":50220,\"cmon2_ctrl_port\":50221"
           << ",\"cmon2_active_mask\":" << cmon2_active_mask
           << ",\"discovery_cpu_mask\":\"0-1\",\"ttl_sec\":" << CHRONO_FABRIC_TTL_SEC
           << ",\"online_nodes\":" << online_cnt
           << ",\"loop_guard\":" << (loop_guard_ ? "true" : "false")
           << ",\"active_tx_trunks\":" << count_used_locked(tx_trunk_used_)
           << ",\"active_rx_trunks\":" << count_used_locked(rx_trunk_used_)
           << ",\"nodes\":[";
        bool fn = true;
        for (const auto &kv : nodes_) {
            if (!fn) ss << ",";
            fn = false;
            const auto &n = kv.second;
            const bool is_on = n.is_stagebox || (now_u <= n.last_seen_unix + CHRONO_FABRIC_TTL_SEC);
            ss << "{\"node_id\":\"" << esc(n.node_id)
               << "\",\"ip\":\"" << esc(n.ip)
               << "\",\"online\":" << (is_on ? "true" : "false")
               << ",\"is_stagebox\":" << (n.is_stagebox ? "true" : "false")
               << ",\"allow_central\":" << (n.allow_central ? "true" : "false")
               << ",\"last_seen_unix\":" << n.last_seen_unix
               << ",\"devices\":[";
            for (size_t i = 0u; i < n.devices.size(); ++i) {
                if (i > 0u) ss << ",";
                const auto &d = n.devices[i];
                ss << "{\"dev_id\":" << static_cast<unsigned>(d.dev_id)
                   << ",\"kind\":" << static_cast<unsigned>(d.kind)
                   << ",\"in_ch\":" << d.in_ch
                   << ",\"out_ch\":" << d.out_ch
                   << ",\"is_attached\":" << (d.is_attached ? "true" : "false")
                   << ",\"is_primary_out\":" << (d.is_primary_out ? "true" : "false")
                   << ",\"peak_dbfs\":" << d.peak_dbfs
                   << ",\"name\":\"" << esc(d.name)
                   << "\",\"backend\":\"" << esc(d.backend) << "\"}";
            }
            ss << "],\"midi_ports\":[";
            for (size_t i = 0u; i < n.midi_ports.size(); ++i) {
                if (i > 0u) ss << ",";
                const auto &mp = n.midi_ports[i];
                ss << "{\"port_id\":" << static_cast<unsigned>(mp.port_id)
                   << ",\"in\":" << (mp.is_input ? "true" : "false")
                   << ",\"out\":" << (mp.is_output ? "true" : "false")
                   << ",\"synth\":" << (mp.is_synth ? "true" : "false")
                   << ",\"name\":\"" << esc(mp.name) << "\"}";
            }
            ss << "]}";
        }
        ss << "],\"midi_panic_count\":" << midi_panic_count_ << ",\"midi_routes\":[";
        for (size_t i = 0u; i < midi_routes_.size(); ++i) {
            if (i > 0u) ss << ",";
            const auto &mr = midi_routes_[i];
            ss << "{\"route_id\":" << mr.route_id
               << ",\"src_node\":\"" << esc(mr.src_node)
               << "\",\"src_port_id\":" << static_cast<unsigned>(mr.src_port_id)
               << ",\"dst_node\":\"" << esc(mr.dst_node)
               << "\",\"dst_port_id\":" << static_cast<unsigned>(mr.dst_port_id)
               << ",\"ch_filter\":" << static_cast<unsigned>(mr.ch_filter)
               << ",\"offset_samples\":" << mr.offset_samples
               << ",\"label\":\"" << esc(mr.label) << "\"}";
        }
        ss << "],\"routes\":[";
        for (size_t i = 0u; i < routes_.size(); ++i) {
            if (i > 0u) ss << ",";
            const auto &r = routes_[i];
            ss << "{\"route_id\":" << r.route_id
               << ",\"src_node\":\"" << esc(r.src_node)
               << "\",\"src_dev_id\":" << static_cast<unsigned>(r.src_dev_id)
               << ",\"src_ch\":" << r.src_ch
               << ",\"dst_node\":\"" << esc(r.dst_node)
               << "\",\"dst_dev_id\":" << static_cast<unsigned>(r.dst_dev_id)
               << ",\"dst_ch\":" << r.dst_ch
               << ",\"gain_db_x10\":" << r.gain_db_x10
               << ",\"flags\":" << static_cast<unsigned>(r.flags)
               << ",\"trunk_tx_ch\":" << r.trunk_tx_ch
               << ",\"trunk_rx_ch\":" << r.trunk_rx_ch
               << ",\"mode\":\"" << esc(r.route_mode)
               << "\",\"label\":\"" << esc(r.label) << "\"}";
        }
        ss << "]}";
        return ss.str();
    }

private:
    static int16_t alloc_trunk_locked(std::array<bool, 256> &used) {
        for (int16_t i = 0; i < 256; ++i) {
            if (!used[static_cast<size_t>(i)]) {
                used[static_cast<size_t>(i)] = true;
                return i;
            }
        }
        return -1;
    }
    static void free_trunk_locked(std::array<bool, 256> &used, int16_t ch) {
        if (ch >= 0 && ch < 256) used[static_cast<size_t>(ch)] = false;
    }
    static uint32_t count_used_locked(const std::array<bool, 256> &used) {
        uint32_t c = 0u;
        for (bool u : used) if (u) ++c;
        return c;
    }

    bool would_create_feedback_loop_locked(const CompiledRoute &req) const {
        if (req.src_node == req.dst_node && req.src_dev_id == req.dst_dev_id) return true;
        for (const auto &ex : routes_) {
            if (ex.src_node == req.dst_node && ex.src_dev_id == req.dst_dev_id &&
                ex.dst_node == req.src_node && ex.dst_dev_id == req.src_dev_id) {
                return true;
            }
        }
        return false;
    }

    std::string                     stagebox_id_;
    mutable std::mutex              m_;
    bool                            loop_guard_ = true;
    std::map<std::string, FabricNode> nodes_;
    std::vector<CompiledRoute>      routes_;
    std::vector<MidiRouteSpec>      midi_routes_;
    std::array<bool, 256>           tx_trunk_used_{};
    std::array<bool, 256>           rx_trunk_used_{};
    uint32_t                        next_route_id_ = 1u;
    uint32_t                        next_midi_route_id_ = 1u;
    uint64_t                        midi_panic_count_ = 0u;
};

} /* namespace chrono::fabric */
#endif /* CHRONO_FABRIC_ORCHESTRATOR_HPP */
