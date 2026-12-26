/*
 * test_chrono_fabric_orchestrator — ChronoOS v1.6.0-fabric unit test:
 *   - Verifies Same-PC (0 network hops), Stagebox <-> PC, and PC A -> Xeon -> PC B transit routing
 *   - Verifies trunk release back into Silent-Skip on route removal
 *   - Verifies CFAB1 HMAC-SHA256-64 signing, tamper rejection, and monotonic seq_nonce anti-replay
 */
#include "chrono/fabric_orchestrator.hpp"
#include "chrono/chrono_fabric_node.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>

int main() {
    using namespace chrono::fabric;
    int fails = 0;

    FabricOrchestrator orch("chrono-xeon");

    FabricNode studio{};
    studio.node_id = "studio-pc";
    studio.ip = "192.0.2.26";
    studio.devices.push_back({ 0u, static_cast<uint8_t>(DeviceKind::VirtualSystemShm), 256u, 256u, true, false, -18.0, "CrossLink_Virtual_System", "shm-v2.1" });
    studio.devices.push_back({ 3u, static_cast<uint8_t>(DeviceKind::PhysicalAsio), 16u, 16u, true, true, -24.0, "Fireface UCX II", "asio" });
    orch.upsert_node(studio);

    FabricNode manul{};
    manul.node_id = "ManulPC";
    manul.ip = "192.0.2.30";
    manul.devices.push_back({ 2u, static_cast<uint8_t>(DeviceKind::VirtualBroadcastTap), 0u, 256u, true, false, -120.0, "OBS Broadcast Tap", "shm-spmc" });
    manul.devices.push_back({ 3u, static_cast<uint8_t>(DeviceKind::PhysicalWasapi), 2u, 2u, true, true, -120.0, "Primary Monitor Out", "wasapi-shared" });
    orch.upsert_node(manul);

    /* 1. Same-PC route -> 0 network hops */
    CompiledRoute r1{}, out1{};
    r1.src_node = "studio-pc"; r1.src_dev_id = 3u; r1.src_ch = 0u;
    r1.dst_node = "studio-pc"; r1.dst_dev_id = 0u; r1.dst_ch = 0u;
    r1.label = "LocalLoop";
    if (!orch.add_route(r1, out1) || out1.route_mode != "SAME_PC" || out1.trunk_tx_ch != -1 || out1.trunk_rx_ch != -1) {
        std::printf("FAIL Same-PC route compilation\n"); ++fails;
    }

    /* 2. Stagebox -> PC route -> allocates RX trunk */
    CompiledRoute r2{}, out2{};
    r2.src_node = "chrono-xeon"; r2.src_dev_id = 1u; r2.src_ch = 0u;
    r2.dst_node = "studio-pc";   r2.dst_dev_id = 0u; r2.dst_ch = 0u;
    r2.label = "VSC->Studio";
    if (!orch.add_route(r2, out2) || out2.route_mode != "STAGEBOX_LINK" || out2.trunk_rx_ch < 0 || out2.trunk_tx_ch != -1) {
        std::printf("FAIL Stagebox->PC route compilation\n"); ++fails;
    }

    /* 3. PC A -> Xeon -> PC B transit route -> allocates both TX and RX trunks */
    CompiledRoute r3{}, out3{};
    r3.src_node = "studio-pc"; r3.src_dev_id = 3u; r3.src_ch = 0u;
    r3.dst_node = "ManulPC";   r3.dst_dev_id = 3u; r3.dst_ch = 0u;
    r3.label = "Studio->ManulMon";
    if (!orch.add_route(r3, out3) || out3.route_mode != "TRANSIT_PC_XEON_PC" || out3.trunk_tx_ch < 0 || out3.trunk_rx_ch < 0) {
        std::printf("FAIL PC A->Xeon->PC B route compilation\n"); ++fails;
    }
    if (orch.active_tx_trunks() != 1u || orch.active_rx_trunks() != 2u) {
        std::printf("FAIL trunk counts expected tx=1 rx=2 got tx=%u rx=%u\n", orch.active_tx_trunks(), orch.active_rx_trunks()); ++fails;
    }

    /* 4. Remove routes -> trunks freed back into Silent-Skip (0 bps) */
    if (!orch.remove_route(out2.route_id) || !orch.remove_route(out3.route_id)) {
        std::printf("FAIL remove_route\n"); ++fails;
    }
    if (orch.active_tx_trunks() != 0u || orch.active_rx_trunks() != 0u) {
        std::printf("FAIL Silent-Skip trunk release: tx=%u rx=%u\n", orch.active_tx_trunks(), orch.active_rx_trunks()); ++fails;
    }

    /* 5. CFAB1 HMAC-SHA256-64 + tamper rejection + anti-replay seq_nonce */
    uint8_t key[32];
    for (uint8_t i = 0u; i < 32u; ++i) key[i] = static_cast<uint8_t>(0xA5u ^ i);
    uint8_t pkt[128];
    const uint8_t payload[4] = { 1, 2, 3, 4 };
    const size_t n = pack_cfab_packet(pkt, sizeof(pkt), CHRONO_CFAB_TYPE_HEARTBEAT, CHRONO_CFAB_FLAG_ALLOW_CENTRAL,
                                      10u, "studio-pc", 2u, payload, 4u, key);
    CfabHeader hdr{};
    if (n == 0u || !orch.verify_cfab_nonce(pkt, n, key, true, "studio-pc", hdr)) {
        std::printf("FAIL valid CFAB1 HMAC packet rejected\n"); ++fails;
    }
    /* Replay same seq_nonce=10 must be rejected */
    if (orch.verify_cfab_nonce(pkt, n, key, true, "studio-pc", hdr)) {
        std::printf("FAIL CFAB1 replay attack accepted\n"); ++fails;
    }
    /* Tampered byte with seq_nonce=11 must be rejected */
    const size_t n2 = pack_cfab_packet(pkt, sizeof(pkt), CHRONO_CFAB_TYPE_HEARTBEAT, CHRONO_CFAB_FLAG_ALLOW_CENTRAL,
                                       11u, "studio-pc", 2u, payload, 4u, key);
    pkt[n2 - 1u] ^= 0x01u;
    if (orch.verify_cfab_nonce(pkt, n2, key, true, "studio-pc", hdr)) {
        std::printf("FAIL tampered CFAB1 HMAC accepted\n"); ++fails;
    }

    /* 6. Verify CFAB2 (:50218/:50219) + ChronoIEM CMON2 (:50220/:50221) Phone 1..16 (32 L/R ch) in topology JSON */
    const std::string topo_js = orch.to_json(12u, 12u, 0x0005u);
    if (topo_js.find("\"protocol\":\"CFAB2\"") == std::string::npos ||
        topo_js.find("\"cfab2_ctrl_port\":50218") == std::string::npos ||
        topo_js.find("\"cfab2_trunk_port\":50219") == std::string::npos ||
        topo_js.find("\"cmon2_audio_port\":50220") == std::string::npos ||
        topo_js.find("\"cmon2_ctrl_port\":50221") == std::string::npos ||
        topo_js.find("\"ChronoIEM Phone 1..16 (L/R)\"") == std::string::npos ||
        topo_js.find("\"out_ch\":32") == std::string::npos) {
        std::printf("FAIL CFAB2/CMON2 Phone 1..16 topology metadata missing\n"); ++fails;
    }

    /* 7. CFAB2 ChronoFabricNode On-Demand Trunk Silent-Skip + HMAC-SHA256-64 + PolyphaseAsrcRt (0 sockets bound) */
    chrono::fabric2::ChronoFabricNode fnode;
    fnode.set_key32(key);
    float in48[48]{}, out64[64]{};
    for (int i = 0; i < 48; ++i) in48[i] = 0.25f * std::sin(2.0f * 3.14159265f * 1000.0f * float(i) / 48000.0f);
    uint8_t cfb2_pkt[512]{};
    /* 0 active crosspoints -> Silent-Skip must emit 0 bytes */
    if (fnode.tx_audio_block_rt(0u, in48, 48u, cfb2_pkt, sizeof(cfb2_pkt)) != 0u) {
        std::printf("FAIL CFAB2 Silent-Skip emitted packet with 0 active routes\n"); ++fails;
    }
    fnode.set_crosspoint(0u, true, 3u, 14u, "192.0.2.10");
    const size_t cfb2_len = fnode.tx_audio_block_rt(3u, in48, 48u, cfb2_pkt, sizeof(cfb2_pkt));
    uint16_t rx_dst_ch = 0u;
    /* Feed 2 blocks so 32-tap polyphase ASRC reaches steady output */
    (void)fnode.rx_audio_block_rt(cfb2_pkt, cfb2_len, out64, 64u, &rx_dst_ch);
    const size_t cfb2_len2 = fnode.tx_audio_block_rt(3u, in48, 48u, cfb2_pkt, sizeof(cfb2_pkt));
    const uint32_t rx_n = fnode.rx_audio_block_rt(cfb2_pkt, cfb2_len2, out64, 64u, &rx_dst_ch);
    if (cfb2_len == 0u || rx_n == 0u || rx_dst_ch != 14u || fnode.auth_rejected() != 0u) {
        std::printf("FAIL CFAB2 valid HMAC-64 audio trunk roundtrip (len=%zu rx_n=%u dst=%u)\n",
                    cfb2_len, rx_n, unsigned(rx_dst_ch));
        ++fails;
    }
    /* Tamper CFAB2 HMAC -> must be rejected and increment auth_rejected() */
    cfb2_pkt[cfb2_len2 - 1u] ^= 0x80u;
    if (fnode.rx_audio_block_rt(cfb2_pkt, cfb2_len2, out64, 64u, &rx_dst_ch) != 0u || fnode.auth_rejected() != 1u) {
        std::printf("FAIL CFAB2 tampered HMAC-64 frame accepted\n"); ++fails;
    }

    std::printf("CHRONO_FABRIC_ORCHESTRATOR_TEST failures=%d\n", fails);
    return fails == 0 ? 0 : 1;
}
