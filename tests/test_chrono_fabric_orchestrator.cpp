/*
 * test_chrono_fabric_orchestrator — ChronoOS v1.6.0-fabric unit test:
 *   - Verifies Same-PC (0 network hops), Stagebox <-> PC, and PC A -> Xeon -> PC B transit routing
 *   - Verifies trunk release back into Silent-Skip on route removal
 *   - Verifies CFAB1 HMAC-SHA256-64 signing, tamper rejection, and monotonic seq_nonce anti-replay
 */
#include "chrono/fabric_orchestrator.hpp"

#include <cstdio>
#include <cstring>

int main() {
    using namespace chrono::fabric;
    int fails = 0;

    FabricOrchestrator orch("chrono-xeon");

    FabricNode studio{};
    studio.node_id = "studio-node";
    studio.ip = "192.0.2.26";
    studio.devices.push_back({ 0u, static_cast<uint8_t>(DeviceKind::VirtualSystemShm), 256u, 256u, true, false, -18.0, "CrossLink_Virtual_System", "shm-v2.1" });
    studio.devices.push_back({ 3u, static_cast<uint8_t>(DeviceKind::PhysicalAsio), 16u, 16u, true, true, -24.0, "Fireface UCX II", "asio" });
    orch.upsert_node(studio);

    FabricNode manul{};
    manul.node_id = "workstation-node";
    manul.ip = "192.0.2.30";
    manul.devices.push_back({ 2u, static_cast<uint8_t>(DeviceKind::VirtualBroadcastTap), 0u, 256u, true, false, -120.0, "OBS Broadcast Tap", "shm-spmc" });
    manul.devices.push_back({ 3u, static_cast<uint8_t>(DeviceKind::PhysicalWasapi), 2u, 2u, true, true, -120.0, "Primary Monitor Out", "wasapi-shared" });
    orch.upsert_node(manul);

    /* 1. Same-PC route -> 0 network hops */
    CompiledRoute r1{}, out1{};
    r1.src_node = "studio-node"; r1.src_dev_id = 3u; r1.src_ch = 0u;
    r1.dst_node = "studio-node"; r1.dst_dev_id = 0u; r1.dst_ch = 0u;
    r1.label = "LocalLoop";
    if (!orch.add_route(r1, out1) || out1.route_mode != "SAME_PC" || out1.trunk_tx_ch != -1 || out1.trunk_rx_ch != -1) {
        std::printf("FAIL Same-PC route compilation\n"); ++fails;
    }

    /* 2. Stagebox -> PC route -> allocates RX trunk */
    CompiledRoute r2{}, out2{};
    r2.src_node = "chrono-xeon"; r2.src_dev_id = 1u; r2.src_ch = 0u;
    r2.dst_node = "studio-node";   r2.dst_dev_id = 0u; r2.dst_ch = 0u;
    r2.label = "VSC->Studio";
    if (!orch.add_route(r2, out2) || out2.route_mode != "STAGEBOX_LINK" || out2.trunk_rx_ch < 0 || out2.trunk_tx_ch != -1) {
        std::printf("FAIL Stagebox->PC route compilation\n"); ++fails;
    }

    /* 3. PC A -> Xeon -> PC B transit route -> allocates both TX and RX trunks */
    CompiledRoute r3{}, out3{};
    r3.src_node = "studio-node"; r3.src_dev_id = 3u; r3.src_ch = 0u;
    r3.dst_node = "workstation-node";   r3.dst_dev_id = 3u; r3.dst_ch = 0u;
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
                                      10u, "studio-node", 2u, payload, 4u, key);
    CfabHeader hdr{};
    if (n == 0u || !orch.verify_cfab_nonce(pkt, n, key, true, "studio-node", hdr)) {
        std::printf("FAIL valid CFAB1 HMAC packet rejected\n"); ++fails;
    }
    /* Replay same seq_nonce=10 must be rejected */
    if (orch.verify_cfab_nonce(pkt, n, key, true, "studio-node", hdr)) {
        std::printf("FAIL CFAB1 replay attack accepted\n"); ++fails;
    }
    /* Tampered byte with seq_nonce=11 must be rejected */
    const size_t n2 = pack_cfab_packet(pkt, sizeof(pkt), CHRONO_CFAB_TYPE_HEARTBEAT, CHRONO_CFAB_FLAG_ALLOW_CENTRAL,
                                       11u, "studio-node", 2u, payload, 4u, key);
    pkt[n2 - 1u] ^= 0x01u;
    if (orch.verify_cfab_nonce(pkt, n2, key, true, "studio-node", hdr)) {
        std::printf("FAIL tampered CFAB1 HMAC accepted\n"); ++fails;
    }

    std::printf("CHRONO_FABRIC_ORCHESTRATOR_TEST failures=%d\n", fails);
    return fails == 0 ? 0 : 1;
}
