/*
 * ChronoOS Lock-Free Shared Memory IPC Bus (/dev/shm/chrono_bus_v1)
 * Copyright (c) 2026 ChronoOS Project. Clean-Room C99 / C++20 Header (0 GPL/LGPL).
 *
 * Architectural Contract:
 *   - Connects Control/WAN Plane (Cores 0-1, chrono_remoted) with NIC DMA & AoIP
 *     Plane (Cores 2-3), Hard-RT Audio & Stage MixRack Plane (Cores 4-9, chrono_audiod),
 *     and Async Blackbox Storage Plane (Cores 10-11).
 *   - Fixed size, 64-byte cache-line aligned, ZERO mutexes, ZERO heap allocations.
 *   - System Telemetry Plane : 60 Hz SeqLock written by chrono_remoted (Cores 0-1).
 *   - Audio & Tandem Split   : 60 Hz SeqLock written by chrono_audiod  (Cores 4-9).
 *   - Remote PFL Audio Ring  : Lock-free SPSC ring (64 x 2048B ULAC-256 stereo frames).
 *   - Control Command Plane  : Lock-free bounded MPSC Vyukov ring (256 x 64B slots).
 *   - Audit Event Plane      : Lock-free monotonic event ring (128 x 192B events).
 */

#ifndef CHRONO_SHM_H
#define CHRONO_SHM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#include <atomic>
#define CHRONO_ALIGN64 alignas(64)
#define CHRONO_ATOMIC(T) std::atomic<T>
#else
#include <stdatomic.h>
#define CHRONO_ALIGN64 __attribute__((aligned(64)))
#define CHRONO_ATOMIC(T) _Atomic T
#endif

#define CHRONO_SHM_PATH          "/chrono_bus_v1"
#define CHRONO_SHM_FS_PATH       "/dev/shm/chrono_bus_v1"
#define CHRONO_SHM_MAGIC         0x4348524F4E4F5331ULL /* "CHRONOS1" */
#define CHRONO_SHM_VERSION       0x00090000U           /* v2.3.1-carbon-rt */

#define CHRONO_CFX_STAGE_CHANNELS 64
#define CHRONO_CFX_SLOTS_PER_CH   4

#define CHRONO_MAX_CORES         16
#define CHRONO_ACTIVE_XEON_CORES 12
#define CHRONO_MAX_AUDIO_CH      256
#define CHRONO_MAX_AUX_BUSES     16
#define CHRONO_AUX_QUICK_STEMS   32
#define CHRONO_CMD_RING_CAPACITY 256
#define CHRONO_EVT_RING_CAPACITY 128
#define CHRONO_PFL_RING_CAPACITY 64
#define CHRONO_PFL_MAX_FRAME_BYTES 2000

/* RF64 260-ch 24-bit @ 48 kHz = 260 * 3 * 48000 = 37,440,000 bytes/sec */
#define CHRONO_RF64_260CH_BYTES_PER_SEC 37440000ULL

/* Core Plane Roles */
enum ChronoCorePlane {
    CHRONO_PLANE_CONTROL_WAN   = 0, /* Cores 0-1  : OS, chrono_remoted, WireGuard, SSH */
    CHRONO_PLANE_NIC_DMA       = 1, /* Cores 2-3  : AoIP NIC DMA & ULAC-256 packet queues */
    CHRONO_PLANE_HARD_RT_AUDIO = 2, /* Cores 4-9  : Hard-RT Stage MixRack & Digital Split */
    CHRONO_PLANE_ASYNC_STORAGE = 3  /* Cores 10-11: NVMe XFS RF64 Blackbox & Pre-Roll */
};

/* WAN Route & NAT Traversal States */
enum ChronoWanRoute {
    CHRONO_WAN_PRIMARY_LAN    = 0,
    CHRONO_WAN_BACKUP_USB     = 1
};

enum ChronoNatState {
    CHRONO_NAT_DISABLED       = 0,
    CHRONO_NAT_PROBING        = 1,
    CHRONO_NAT_DIRECT_P2P     = 2,
    CHRONO_NAT_RELAY_FALLBACK = 3
};

/* Audio Engine & Recorder States */
enum ChronoHubState {
    CHRONO_HUB_OFFLINE          = 0,
    CHRONO_HUB_STANDBY          = 1,
    CHRONO_HUB_LOCKED_STREAMING = 2,
    CHRONO_HUB_LINK_GAP         = 3
};

enum ChronoRecState {
    CHRONO_REC_STOPPED            = 0,
    CHRONO_REC_PREROLL_ARMED      = 1,
    CHRONO_REC_RECORDING          = 2,
    CHRONO_REC_MIRROR_FAULT       = 3,
    CHRONO_REC_DISK_LOW_SAFE_STOP = 4
};

/* Digital Split Tap Point per Channel */
enum ChronoSplitTapMode {
    CHRONO_TAP_PRE_DSP    = 0, /* Bit-exact post Hot-Spare A/B, before Stage EQ/Comp/Fader */
    CHRONO_TAP_POST_CLEAN = 1  /* Post 0-latency Stage HPF + Adaptive 50/60 Hz De-Hum */
};

/* Remote PFL Source Select */
enum ChronoPflSourceType {
    CHRONO_PFL_SRC_CHANNEL  = 0, /* Input channel 0..255 (mono -> stereo) */
    CHRONO_PFL_SRC_STAGE_PA = 1, /* Stage Main PA L/R */
    CHRONO_PFL_SRC_AUX_IEM  = 2, /* Musician Stereo Aux/IEM 1..16 */
    CHRONO_PFL_SRC_CUE_BUS  = 3  /* Stage Engineer Cue / PFL L/R */
};

/* Control -> RT Command Opcodes */
enum ChronoCmdOpcode {
    CHRONO_CMD_NOP              = 0,
    CHRONO_CMD_SET_ON_AIR_LOCK  = 1,  /* param_u32[0] = 0 or 1 */
    CHRONO_CMD_SET_AUX_MASTER   = 2,  /* param_u32[0] = bus (1..16), param_i32[0] = gain_x10 */
    CHRONO_CMD_SET_AUX_SEND     = 3,  /* param_u32[0] = bus (1..16), param_u32[1] = ch (0..31), param_i32[0] = gain_x10 */
    CHRONO_CMD_SET_PFL_CHANNEL  = 4,  /* param_u32[0] = ch (0..255) */
    CHRONO_CMD_SET_MATRIX_XP    = 5,  /* param_u32[0] = src_ch, param_u32[1] = dst_ch, param_i32[0] = gain_x10 */
    CHRONO_CMD_REC_TRANSPORT    = 6,  /* param_u32[0] = ChronoRecState (0=stop,1=arm,2=rec), param_u32[1] = preroll_sec */
    CHRONO_CMD_ENGINE_STOP      = 7,  /* Blocked by 423 Locked when on_air_locked == 1 */
    CHRONO_CMD_SET_STAGE_PREAMP = 8,  /* param_u32[0] = ch (0..255), param_i32[0] = preamp_db_x10, param_u32[1] = polarity */
    CHRONO_CMD_SET_SPLIT_TAP    = 9,  /* param_u32[0] = ch (0..255), param_u32[1] = ChronoSplitTapMode */
    CHRONO_CMD_SET_STAGE_FADER  = 10, /* param_u32[0] = ch (0..255), param_i32[0] = fader_db_x10, param_u32[1] = mute(0/1) */
    CHRONO_CMD_SET_EQ_BAND      = 11, /* param_u32[0]=ch, [1]=band(0..7), [2]=freq_hz, [3]=type|on<<8; param_i32[0]=gain_x10, [1]=q_x100 */
    CHRONO_CMD_SET_COMP         = 12, /* param_u32[0]=ch, [1]=on(0/1), [2]=mode; param_i32[0]=thresh_x10, [1]=ratio_x10 */
    CHRONO_CMD_SET_DEHUM_HPF    = 13, /* param_u32[0]=ch, [1]=dehum_on, [2]=dehum_60hz, [3]=hpf_hz */
    CHRONO_CMD_KILL_FEEDBACK    = 14, /* param_u32[0]=ch (0..255) */
    CHRONO_CMD_SET_HOT_SPARE    = 15, /* param_u32[0]=ch (0..255), param_u32[1]=use_b(0/1) */
    CHRONO_CMD_SET_PFL_CONFIG   = 16, /* param_u32[0]=src_type, [1]=src_idx, [2]=ulac_profile(0..3) */
    CHRONO_CMD_SET_SPLIT_DEST   = 17, /* param_u32[0]=ipv4_netorder, [1]=udp_port, [2]=enable(0/1), [3]=profile(0..3) */
    CHRONO_CMD_SET_TEST_SOURCE  = 18, /* param_u32[0]=mode(0=alsa/live,1=det_test_256ch,2=hum_test), [1]=active_ch */
    CHRONO_CMD_SET_TIE_LINE     = 19, /* param_u32[0]=dir(0=off,1=studio_to_stage,2=stage_to_studio), [1]=active(0/1) */
    CHRONO_CMD_SET_MATRIX_ROUTE = 20, /* param_u32[0]=dst(0..511), [1]=src(0..511); param_i32[0]=gain_x10 */
    CHRONO_CMD_SET_DUAL_PATH    = 21, /* param_u32[0]=enable(0/1), [1]=path_b_ip_be, [2]=path_b_port, [3]=drop_mask */
    CHRONO_CMD_SCENE_SAVE       = 22, /* param_u32[0]=slot(0..63) */
    CHRONO_CMD_SCENE_RECALL     = 23, /* param_u32[0]=slot(0..63), [1]=morph_ms(0..5000) */
    CHRONO_CMD_SET_RECALL_SAFE    = 24, /* param_u32[0]=ch(0..255), [1]=safe(0/1) */
    CHRONO_CMD_SAVE_SHOW_NOW      = 25, /* Force atomic write of /etc/chrono/active_show.chrshow */
    CHRONO_CMD_SET_HOTPLUG_POLICY = 26, /* param_u32[0]=0(SMART_STAGE)|1(FULL_AUTO)|2(MANUAL_QUARANTINE) */
    CHRONO_CMD_APPROVE_AUDIO_DEV  = 27, /* param_u32[0]=slot(1..7), param_u32[1]=start_ch(0xFFFF=auto) */
    CHRONO_CMD_SIM_HOTPLUG_DEV    = 28, /* param_u32[0]=plug(1|0), param_u32[1]=ch(2..32), param_u32[2]=seed, param_i32[0]=ppm_x10 */
    CHRONO_CMD_MIDI_PANIC         = 29, /* All Notes Off + All Sound Off + LAN emergency Note Off */
    CHRONO_CMD_MIDI_SET_INST      = 30, /* u32[0]=slot(0..15), [1]=engine|preset<<8, [2]=ch_mask|port<<16, [3]=stem|flags<<8; i32[0]=gain_x10, [1]=transpose, [2]=lo|hi<<8 */
    CHRONO_CMD_MIDI_LEARN         = 31, /* u32[0]=mode(0=cancel,1=arm,2=clear_slot), [1]=target_type, [2]=target_idx, [3]=slot */
    CHRONO_CMD_MIDI_CLICK         = 32, /* u32[0]=enable(0/1), [1]=bpm_x10(400..2800), [2]=stem(0..31); i32[0]=gain_x10 */
    CHRONO_CMD_LAN_MIDI_CFG       = 33, /* u32[0]=mcast_on(0/1), [1]=fwd_port_mask, [2]=tx_clock(0/1), [3]=sim_loss_pct */
    CHRONO_CMD_LAN_MIDI_PEER      = 34, /* u32[0]=op(1=add,0=del), [1]=ipv4_be, [2]=port, [3]=port_mask|flags<<16 */
    CHRONO_CMD_USB_OUT_PATCH      = 35, /* u32[0]=usb_out_ch(0..63), [1]=src_type(0..6), [2]=src_idx, [3]=foldback_exclude(0/1) */
    CHRONO_CMD_MIDI_INJECT_RAW    = 36, /* ON-AIR guarded: u32[0]=port(0..15), [1]=b0|b1<<8|b2<<16|len<<24, [2]=offset_ns, [3]=flags */
    CHRONO_CMD_MIDI_SIM_UNPLUG    = 37, /* ON-AIR guarded: u32[0]=port(0..15) */
    CHRONO_CMD_SFZ_RELOAD_BANK    = 38, /* u32[0]=inst_slot(0..15), [1]=bank_id_hash */
    CHRONO_CMD_MIDI_USB_OUT_SIM   = 39, /* ON-AIR guarded: u32[0]=sim_out_channels(2..64) */
    CHRONO_CMD_SET_CHANNEL_48V_PAD= 40, /* u32[0]=ch(0..255), [1]=phantom_48v(0/1), [2]=pad_on(0/1), [3]=phase_inv(0/1) */
    CHRONO_CMD_SET_TANDEM_SECURITY= 41, /* u32[0]=hmac_required(0/1), [1]=reload_key_file(0/1) */
    CHRONO_CMD_SET_REC_LOW_MIB    = 42, /* u32[0]=low_space_limit_mib (default 512 MiB) */
    CHRONO_CMD_RESET_R128         = 43, /* Reset ITU-R BS.1770-4 / EBU R128 Integrated & Max True-Peak */
    CHRONO_CMD_ALSA_HOTPLUG_CTL   = 44, /* u32[0]=op(0=detach_card,1=attach_card,2=rescan), [1]=card_idx, [2]=req_channels(1..64) */
    CHRONO_CMD_SET_AOIP_RX_CFG    = 45, /* u32[0]=asrc_bypass(0/1), [1]=buffer_ms_x10, [2]=allow_single_nic_2022_7(0/1) */
    CHRONO_CMD_MT_LOAD            = 46, /* u32[0]=mode(0=OFF,1=VSC,2=LAN_SPLIT), [1]=pin_to_ram(0/1), [2]=lan_offset, [3]=loop(0/1) */
    CHRONO_CMD_MT_TRANSPORT       = 47, /* u32[0]=act(0=STOP,1=PLAY,2=PAUSE,3=SEEK,4=LOOP,5=TRIM,6=MODE), [1]=p1, [2]=p2, [3]=p3; i32[0]=trim_x10 */
    CHRONO_CMD_MT_JOB             = 48, /* u32[0]=job_id, [1]=op(1=FINALIZE,2=GEN_DEMO,3=IMPORT_VAULT), [2]=ch, [3]=dur_sec */
    CHRONO_CMD_SET_IEM_BUS_DSP    = 49, /* u32[0]=bus(1..16), [1]=block(1..4), [2]=flags/mode, [3]=p3; i32[0..3]=x100 */
    CHRONO_CMD_SET_IEM_AUTH       = 50, /* u32[0]=op(1=set_pin,2=set_audio_stream), [1]=bus(1..16), [2]=val */
    CHRONO_CMD_CFX_CONTROL        = 51, /* u32[0]=op(1=insert,2=bypass,3=preset,4=param), [1]=ch(0..63), [2]=slot(0..3), [3]=id_or_idx; i32[0]=val_x1000 */
    CHRONO_CMD_CLEAR_CLIP_ALERTS  = 52, /* u32[0]=ch(0..255 or 0xFFFF for all) */
    CHRONO_CMD_RESET_RT_JITTER    = 53, /* Reset min/max/p99/histogram on isolated RT cores 4..9 */
    CHRONO_CMD_QUICK_AIR_CTL      = 54  /* u32[0]=active(0/1), [1]=src(0=ALSA,1=BUILTIN_MT,2=SESSION_MT), [2]=channels(1..256), [3]=loop(0/1) */
};

#define CHRONO_MAX_MIDI_PORTS    16
#define CHRONO_MAX_LAN_MIDI_PEER 16
#define CHRONO_MAX_MIDI_INST     16
#define CHRONO_MAX_MIDI_STEMS    32
#define CHRONO_MAX_USB_OUT_CH    64
#define CHRONO_MAX_MIDI_CC_VIS   16

enum ChronoMidiEngineType {
    CHRONO_MIDI_ENG_OFF         = 0,
    CHRONO_MIDI_ENG_SFZ_SAMPLER = 1,
    CHRONO_MIDI_ENG_VA_FM_SYNTH = 2,
    CHRONO_MIDI_ENG_EXT_THRU    = 3
};

enum ChronoUsbOutSrcType {
    CHRONO_USBOUT_OFF        = 0,
    CHRONO_USBOUT_STAGE_PA_L = 1,
    CHRONO_USBOUT_STAGE_PA_R = 2,
    CHRONO_USBOUT_MIDI_STEM  = 3, /* src_idx = 0..31 (MidiStem 1..32) */
    CHRONO_USBOUT_AUX_IEM_L  = 4, /* src_idx = 0..15 */
    CHRONO_USBOUT_AUX_IEM_R  = 5, /* src_idx = 0..15 */
    CHRONO_USBOUT_INPUT_CH   = 6, /* src_idx = 0..255 */
    CHRONO_USBOUT_CUE_L      = 7,
    CHRONO_USBOUT_CUE_R      = 8
};

typedef struct ChronoMidiPortInfo {
    uint8_t  present;
    uint8_t  port_index;
    uint8_t  lan_fwd_enabled;
    uint8_t  active_notes;
    uint32_t rx_events;
    uint32_t tx_events;
    uint64_t last_activity_ms;
    char     hw_uid[32];
    char     name[32];
} ChronoMidiPortInfo;

typedef struct ChronoLanMidiPeerInfo {
    uint8_t  active;
    uint8_t  is_dynamic;
    uint8_t  sync_mode;       /* 0=Direct LAN, 1=Audio-Synced */
    uint8_t  direction_flags; /* bit0=TX, bit1=RX */
    uint16_t udp_port;
    uint16_t port_mask;
    uint32_t ipv4_be;
    uint32_t tx_packets;
    uint32_t rx_packets;
    char     ip_str[20];
    char     name[20];
} ChronoLanMidiPeerInfo;

typedef struct ChronoMidiInstSlot {
    uint8_t  engine;          /* ChronoMidiEngineType */
    uint8_t  preset_id;       /* 0=DrumKit, 1=FM EP, 2=SawLead, 3=ZdfBass, 4=Pad, 5=Organ, 6=Grand/SFZ */
    uint8_t  src_port;        /* 0xFF = ALL MIDI, 0..15 = specific USB port, 0xFE = LAN only */
    uint8_t  output_stem;     /* Base MidiStem 0..31 */
    uint16_t ch_mask;         /* Bitmask of MIDI channels 1..16 (bit 0 = Ch 1, bit 9 = Ch 10) */
    int8_t   transpose;       /* -24..+24 semitones */
    uint8_t  key_lo;          /* 0..127 */
    uint8_t  key_hi;          /* 0..127 */
    uint8_t  active_voices;
    int16_t  gain_db_x10;
    char     bank_name[24];
} ChronoMidiInstSlot;

typedef struct ChronoMidiCcBinding {
    uint8_t  active;
    uint8_t  cc_num;
    uint8_t  ch_filter;       /* 0xFF = Omni, 0..15 = Ch 1..16 */
    uint8_t  target_type;     /* 1=Fader, 2=Mute, 3=AuxMaster, 4=InstGain */
    uint16_t target_idx;
    uint16_t last_val;
} ChronoMidiCcBinding;

typedef struct ChronoUsbOutPatch {
    uint8_t  src_type;        /* ChronoUsbOutSrcType */
    uint8_t  foldback_exclude;/* 1 = exclude from 2-ch stereo foldback (e.g. Click/Cue) */
    uint16_t src_idx;
} ChronoUsbOutPatch;

enum ChronoHotplugPolicy {
    CHRONO_AUTO_AIR_SMART_STAGE       = 0,
    CHRONO_AUTO_AIR_FULL_AUTO         = 1,
    CHRONO_AUTO_AIR_MANUAL_QUARANTINE = 2
};

enum ChronoAudioDevState {
    CHRONO_DEV_OFFLINE           = 0,
    CHRONO_DEV_STABILIZING_350MS = 1,
    CHRONO_DEV_READY_MUTED       = 2,
    CHRONO_DEV_LIVE              = 3,
    CHRONO_DEV_QUARANTINED       = 4,
    CHRONO_DEV_UNPLUGGED         = 5
};

#define CHRONO_MAX_HW_AUDIO_DEVS 8

typedef struct ChronoAudioDevSlot {
    uint8_t  present;
    uint8_t  state;
    uint8_t  is_master;
    uint8_t  is_usb;
    uint8_t  is_virtual;
    uint8_t  known_in_show;
    uint8_t  in_channels;
    uint8_t  out_channels;
    uint16_t start_matrix_ch;
    int16_t  asrc_ppm_x10;
    int16_t  peak_dbfs_x10;
    uint16_t fade_permille;
    uint32_t sample_rate;
    uint32_t asrc_slips;
    uint32_t xruns;
    char     hw_uid[40];
    char     name[40];
} ChronoAudioDevSlot;

/* Event Severity */
enum ChronoEventLevel {
    CHRONO_EVT_INFO     = 0,
    CHRONO_EVT_WARN     = 1,
    CHRONO_EVT_SECURITY = 2,
    CHRONO_EVT_CRITICAL = 3
};

/* Per-Core Hardware & RT Jitter Telemetry */
typedef struct ChronoCoreMetrics {
    uint8_t  core_id;
    uint8_t  online;
    uint8_t  plane_role;      /* ChronoCorePlane */
    uint8_t  reserved0;
    uint16_t usage_permille;  /* 0..1000 => 0.0%..100.0% */
    uint16_t freq_mhz;        /* Current scaling_cur_freq / cpuinfo MHz */
    int32_t  temp_mc;         /* coretemp millidegrees C (e.g., 36000 = 36.0 C) */
    uint32_t jitter_min_ns;   /* Live RT wakeup jitter min (ns) */
    uint32_t jitter_avg_ns;   /* Live RT wakeup jitter avg (ns) */
    uint32_t jitter_p99_ns;   /* Live RT wakeup jitter P99 (ns) */
    uint32_t jitter_max_ns;   /* Live RT wakeup jitter max (ns) */
    uint64_t jitter_samples;  /* Total wakeup samples measured */
} ChronoCoreMetrics;

/* Direct Atomic RT Jitter Mailboxes (128-byte aligned to defeat Intel Haswell-EP L2 adjacent-line prefetcher false sharing) */
typedef struct CHRONO_ALIGN64 ChronoRtJitterCell {
    CHRONO_ATOMIC(uint32_t) min_ns;
    CHRONO_ATOMIC(uint32_t) avg_ns;
    CHRONO_ATOMIC(uint32_t) p99_ns;
    CHRONO_ATOMIC(uint32_t) max_ns;
    CHRONO_ATOMIC(uint64_t) samples;
    CHRONO_ATOMIC(uint64_t) updated_mono_ns;
    uint8_t pad[96];
} ChronoRtJitterCell;

/* 60-100 Hz SeqLock System Telemetry Snapshot Payload (written by chrono_remoted on Cores 0-1) */
typedef struct ChronoTelemetryFrame {
    /* 1. System Passport & A/B Boot State */
    char     os_version[32];
    char     kernel_release[48];
    char     hostname[32];
    char     active_slot;          /* 'A' or 'B' */
    char     standby_slot;         /* 'B' or 'A' */
    char     last_rollback_from;   /* 'A', 'B', or '\0' */
    uint8_t  boot_ok;              /* 1 once iTCO_wdt Health-Gate passed */
    uint8_t  is_trial_boot;        /* 1 during unconfirmed try_slot boot */
    uint8_t  on_air_locked;        /* 1 = Hard broadcast safety interlock active */
    uint16_t reserved_sys;
    uint64_t uptime_sec;
    uint64_t timestamp_mono_ns;

    /* 2. Hardware Health: 12 Xeon Physical Cores, Chipkill ECC, Watchdog, NVMe & XFS */
    uint32_t          online_cores;
    uint32_t          package_temp_mc;
    ChronoCoreMetrics cores[CHRONO_MAX_CORES];

    uint8_t  ecc_active;
    char     ecc_mode[15];         /* e.g. "S4ECD4ED" */
    uint64_t ecc_ce_count;         /* Correctable ECC errors across mc0+mc1 */
    uint64_t ecc_ue_count;         /* Uncorrectable ECC errors across mc0+mc1 */

    uint8_t  wdt_active;           /* /dev/watchdog0 armed */
    uint8_t  reserved_wdt;
    uint16_t wdt_timeout_sec;      /* 25s */
    uint32_t wdt_feed_interval_ms; /* 5000ms */

    int32_t  nvme_temp_mc;         /* NVMe Composite temperature (mC) */
    uint8_t  nvme_wear_pct;        /* Percentage Used (0..100) */
    uint8_t  rec_mounted;          /* 1 if /var/rec XFS mounted */
    uint16_t reserved_nvme;
    uint32_t nvme_media_errors;
    uint64_t rec_total_bytes;
    uint64_t rec_free_bytes;
    uint32_t rec_rf64_260ch_mins;  /* Remaining minutes at 260-ch 24-bit/48kHz RF64 */
    uint32_t staged_files_count;

    /* 3. Network, WireGuard WAN Overlay & 60s Dead-Man's Rollback State */
    uint8_t  eth0_link_up;
    uint8_t  wan_active_route;     /* ChronoWanRoute */
    uint8_t  backup_link_up;
    uint8_t  coord_nat_state;      /* ChronoNatState */
    uint32_t eth0_speed_mbps;
    uint32_t eth0_mtu;
    char     eth0_ipv4[24];
    char     backup_iface[16];
    uint64_t eth0_rx_bytes;
    uint64_t eth0_tx_bytes;
    uint64_t eth0_rx_drops;
    uint64_t eth0_tx_drops;

    uint8_t  wg_up;
    uint8_t  net_tx_pending;       /* 1 = 60s Dead-Man's Network Rollback timer active */
    uint16_t wg_listen_port;
    uint16_t net_tx_seconds_left;  /* Countdown 60..0 */
    uint16_t net_rollback_count;   /* Total auto-rollbacks executed since boot */
    int32_t  wg_handshake_age_sec; /* -1 if no peer handshake yet */
    uint32_t wg_peers_count;
    char     wg_overlay_ip[24];
    char     wg_peer_endpoint[48];
    char     wg_public_key[48];
    char     coord_discovered_ep[48];
    char     net_tx_id[24];
    uint64_t wg_rx_bytes;
    uint64_t wg_tx_bytes;

    /* 3b. Phase-4/5 HiL NetEm Guard, RF64 Vault Export & Self-Healing Telemetry */
    uint8_t  netem_active;
    uint8_t  vault_active_exports;
    uint16_t netem_loss_pct_x10;
    uint16_t netem_delay_ms;
    uint16_t netem_sec_left;
    uint16_t vault_throttle_mib_s;
    uint16_t daemon_respawns;      /* Total fast (<250ms) PID 1 daemon respawns */
    uint16_t pending_role_requests;/* Live count of pending user/role requests for HUD badge */
    uint16_t reserved_p6_net;
    uint32_t rf64_salvaged_count;  /* Unclosed RF64 files auto-salvaged after power loss/crash */
    uint32_t wan_flood_rejected;   /* Connections rejected by Slowloris/quota/rate-limit guard */

    /* 4. Mirrored Audio Summary for legacy consumers */
    uint8_t  ulac_hubd_state;      /* ChronoHubState */
    uint8_t  rf64_rec_state;       /* ChronoRecState */
    uint16_t active_audio_ch;      /* 0..256 */
    uint32_t audio_sample_rate;    /* 48000 / 96000 */
    uint16_t pfl_target_ch;        /* 0..255 */
    int16_t  lufs_m_x10;           /* Momentary LUFS * 10 (e.g. -230 = -23.0 LUFS) */
    int16_t  lufs_s_x10;           /* Short-term LUFS * 10 */
    int16_t  lufs_i_x10;           /* Integrated LUFS * 10 */
    int16_t  true_peak_dbtp_x10;   /* True-Peak dBTP * 10 */
    int16_t  reserved_aud;
    int16_t  peak_dbfs_x10[CHRONO_MAX_AUDIO_CH];
    int16_t  rms_dbfs_x10[CHRONO_MAX_AUDIO_CH];
    int16_t  aux_master_gain_x10[CHRONO_MAX_AUX_BUSES];
    int16_t  aux_send_gain_x10[CHRONO_MAX_AUX_BUSES][CHRONO_AUX_QUICK_STEMS];
} ChronoTelemetryFrame;

/* Phase-3 Hard-RT Audio Plane & Tandem Split Manifest Snapshot (written by chrono_audiod on Cores 4-9) */
typedef struct ChronoAudioState {
    uint8_t  audiod_online;
    uint8_t  hub_state;                 /* ChronoHubState */
    uint8_t  rec_state;                 /* ChronoRecState */
    uint8_t  alsa_clock_mode;           /* 0=MONOTONIC, 1=ALSA_MMAP_HW */
    uint16_t active_audio_ch;           /* 0..256 */
    uint16_t dsp_active_ch;             /* 0..256 (default 64) */
    uint32_t sample_rate;               /* 48000 */
    uint32_t block_samples;             /* 48 (1.000 ms @ 48 kHz) */
    uint32_t stage_lookahead_samples;   /* Strictly 0 for Stage PA & Aux/IEM! */
    uint32_t rt_alloc_count;            /* Strictly 0 inside RT cycle! */
    uint32_t dsp_proc_us_avg;           /* Average 1 ms block DSP processing time (us) */
    uint32_t dsp_proc_us_max;           /* Worst-case 1 ms block DSP processing time (us) */
    uint32_t alsa_xruns;
    uint32_t test_source_mode;          /* 0=live/ALSA, 1=deterministic 256ch, 2=50Hz hum+tone */
    char     alsa_card_name[32];

    /* 256-ch Ethernet Digital Split Transport (CPU 2-3, port 50210) */
    uint8_t  split_tx_enabled;
    uint8_t  split_profile;             /* 0=L0 Lossless */
    uint16_t split_dest_port;           /* 50210 */
    uint32_t split_active_channels;
    uint64_t split_tx_packets;
    uint64_t split_tx_bytes;
    uint64_t split_tx_frames;
    char     split_dest_ip[24];

    /* RF64 Poly-WAV Blackbox + RAM Pre-Roll (CPU 10-11) */
    uint32_t rf64_preroll_sec;          /* 15..60 (default 30) */
    uint32_t rf64_chunk_max_us;         /* Worst-case 4 MiB write latency (us) */
    uint32_t rf64_overruns;
    uint32_t rf64_channels;             /* 260 */
    uint64_t rf64_written_frames;
    uint64_t rf64_written_bytes;
    char     rf64_filename[64];

    /* Remote PFL Stream Config */
    uint8_t  pfl_src_type;              /* ChronoPflSourceType */
    uint8_t  pfl_profile;               /* 0=L0, 1=L1, 2=L2, 3=L3 */
    uint16_t pfl_src_idx;               /* 0..255 or Aux 1..16 */
    uint32_t pfl_kbps;                  /* Live bitrate (kbps) */

    /* Metering & Broadcast Loudness */
    int16_t  stage_pa_peak_x10[2];      /* L/R peak dBFS * 10 */
    int16_t  stage_pa_rms_x10[2];
    int16_t  lufs_m_x10;
    int16_t  lufs_s_x10;
    int16_t  lufs_i_x10;
    int16_t  true_peak_dbtp_x10;
    int16_t  peak_dbfs_x10[CHRONO_MAX_AUDIO_CH];
    int16_t  rms_dbfs_x10[CHRONO_MAX_AUDIO_CH];
    int16_t  split_peak_dbfs_x10[CHRONO_MAX_AUDIO_CH]; /* Post-tap Studio Split level */

    /* 16 x Stereo Aux / IEM Mixers */
    int16_t  aux_master_gain_x10[CHRONO_MAX_AUX_BUSES];
    int16_t  aux_send_gain_x10[CHRONO_MAX_AUX_BUSES][CHRONO_AUX_QUICK_STEMS];

    /* Tandem Split Manifest (60 Hz Stage <-> Studio Synchronization) */
    uint32_t manifest_revision;
    uint32_t clip_alert_count;
    int16_t  stage_preamp_db_x10[CHRONO_MAX_AUDIO_CH];
    int16_t  ref_preamp_db_x10[CHRONO_MAX_AUDIO_CH];
    int16_t  studio_trim_comp_db_x10[CHRONO_MAX_AUDIO_CH]; /* -(stage_preamp - ref_preamp) */
    int16_t  stage_fader_db_x10[CHRONO_MAX_AUDIO_CH];
    uint8_t  tap_mode[CHRONO_MAX_AUDIO_CH];                /* 0=TAP_PRE_DSP, 1=TAP_POST_CLEAN */
    uint8_t  hot_spare_active_b[CHRONO_MAX_AUDIO_CH];
    uint8_t  stage_muted[CHRONO_MAX_AUDIO_CH];
    uint8_t  adc_clip_alert[CHRONO_MAX_AUDIO_CH];
    uint16_t feedback_notch_hz[CHRONO_MAX_AUDIO_CH][4];
    char     channel_name[CHRONO_MAX_AUDIO_CH][24];
    char     tie_line_msg[128];

    /* Phase-4: 512x512 AoIP RX, SMPTE 2022-7 Dual-Path, Engineer Tie-Line, 16x ULAC-IEM & 64 Scenes */
    uint64_t aoip_rx_packets;
    uint64_t aoip_rx_frames;
    uint64_t aoip_rx_fec_recovered;
    uint32_t aoip_rx_gaps;
    uint32_t matrix_active_routes;
    uint32_t matrix_rcu_gen;

    uint8_t  smpte_dual_path_enabled;
    uint8_t  smpte_drop_mask;           /* bit0=sim drop Path A, bit1=sim drop Path B */
    uint16_t smpte_path_b_port;         /* default 50216 */
    uint64_t smpte_path_a_pkts;
    uint64_t smpte_path_b_pkts;
    uint64_t smpte_dedup_merged;
    uint32_t smpte_lost_frames;

    uint8_t  tie_line_studio_ptt;
    uint8_t  tie_line_stage_ptt;
    uint8_t  cue_dim_active;
    uint8_t  reserved_tl;
    int16_t  cue_dim_db_x10;            /* -200 (-20.0 dB) when active, 0 otherwise */
    int16_t  cue_bus_peak_x10[2];

    uint16_t iem_active_mask;           /* Bitmask of Aux 1..16 with active CIEM1 subscribers */
    uint16_t iem_frame_samples;         /* 24 (0.50 ms) or 48 (1.00 ms) */
    uint8_t  iem_twin_tail_enabled;
    uint8_t  active_scene_id;           /* 0..63 */
    uint8_t  morph_active;
    uint8_t  show_restored_on_boot;
    uint16_t morph_progress_permille;   /* 0..1000 */
    uint16_t reserved_sc;
    uint32_t show_save_count;
    uint64_t scenes_saved_mask;         /* Bitmask of saved scene slots 0..63 */
    uint64_t iem_tx_packets[CHRONO_MAX_AUX_BUSES];
    uint8_t  recall_safe[CHRONO_MAX_AUDIO_CH];

    /* Phase-6A Multi-Card Hot-Plug Audio Devices (2..64 ch), Q24 ASRC & Auto-Air Policy */
    uint8_t  hotplug_policy;
    uint8_t  active_hw_devices;
    uint8_t  rawmidi_ready;
    uint8_t  usb_irq_pinned;
    ChronoAudioDevSlot hw_devs[CHRONO_MAX_HW_AUDIO_DEVS];

    /* Phase-6B: USB RawMIDI (16 ports), Bidirectional LAN MIDI Hub (LVSP 0x8),
     * 256-Voice ECC RAM Multi-Sampler/Synth & Multi-Channel USB Out (2..64 ch) */
    uint8_t  lan_midi_mcast_on;
    uint8_t  lan_midi_tx_clock;
    uint8_t  midi_learn_active;
    uint8_t  midi_learn_target_type;
    uint16_t midi_learn_target_idx;
    uint16_t midi_learn_last_cc;
    uint16_t midi_active_voices;
    uint16_t midi_peak_voices;
    uint32_t midi_voices_stolen;
    uint32_t midi_unplug_panic_count;
    int32_t  midi_last_onset_err_samples;
    uint8_t  midi_click_on;
    uint8_t  midi_click_stem;
    uint16_t midi_click_bpm_x10;
    uint8_t  usb_out_active_ch;
    uint8_t  usb_out_foldback_active;
    uint16_t sfz_loaded_regions;
    uint32_t sfz_loaded_bytes;
    uint32_t sfz_rcu_gen;
    uint32_t lan_midi_epoch_resets;
    uint64_t lan_midi_tx_pkts;
    uint64_t lan_midi_tx_events;
    uint64_t lan_midi_rx_pkts;
    uint64_t lan_midi_rx_events;
    uint64_t lan_midi_rx_deduped;
    ChronoMidiPortInfo    midi_ports[CHRONO_MAX_MIDI_PORTS];
    ChronoLanMidiPeerInfo lan_midi_peers[CHRONO_MAX_LAN_MIDI_PEER];
    ChronoMidiInstSlot    midi_inst[CHRONO_MAX_MIDI_INST];
    ChronoMidiCcBinding   midi_cc_map[CHRONO_MAX_MIDI_CC_VIS];
    ChronoUsbOutPatch     usb_out_patch[CHRONO_MAX_USB_OUT_CH];
    int16_t               midi_stem_peak_x10[CHRONO_MAX_MIDI_STEMS];
    int16_t               usb_out_peak_x10[CHRONO_MAX_USB_OUT_CH];

    /* Phase-U3 (v1.4.0-unified): CLNK v2 Duplex, PlayoutBuffer/timeline_lock, CSPL2 HMAC-64,
     * 512x512 Sparse Matrix, 1..64ch ALSA Duplex + Netlink Hot-Plug, ITU-R BS.1770-4 R128 & RF64 ENOSPC Guard */
    uint8_t  clnk_session_active;
    uint8_t  aoip_rx_asrc_bypass;
    uint8_t  aoip_rx_in_gap;
    uint8_t  smpte_single_nic_blocked;
    uint32_t clnk_beacons_tx;
    uint32_t clnk_peer_rx_port;
    char     clnk_peer_name[32];
    uint32_t aoip_rx_fill_samples;
    int32_t  aoip_rx_pll_ppm;
    uint32_t aoip_rx_tl_relocks;
    int32_t  aoip_rx_tl_last_delta;
    uint64_t aoip_rx_underruns;
    uint64_t aoip_rx_exact_frames;
    int32_t  aoip_rx_max_err;
    uint32_t aoip_tx_pacing_us;

    uint8_t  auth_hmac_required;
    uint8_t  cspl2_enabled;
    uint16_t reserved_u3_auth;
    uint64_t auth_rejected_packets;
    uint64_t cspl2_tx_packets;
    uint64_t cspl2_rx_cmds;
    uint64_t phantom_48v_mask[4];
    uint64_t pad_on_mask[4];
    uint64_t phase_inv_mask[4];

    int16_t  lra_lu_x10;
    int16_t  max_true_peak_dbtp_x10;
    int16_t  cue_lufs_m_x10;
    int16_t  cue_lufs_s_x10;
    int16_t  cue_lufs_i_x10;
    int16_t  cue_true_peak_dbtp_x10;

    uint32_t rf64_low_space_limit_mib;
    uint32_t rf64_free_mib;
    uint32_t rf64_safe_stop_count;
    uint32_t uevent_hotplug_events;
    uint8_t  alsa_cap_channels;
    uint8_t  alsa_play_channels;
    uint16_t upper_out_peak_240_x10;
    int32_t  upper_out_sample0_240;
    int32_t  aoip_rx_sample0_250;

    /* Phase-U5 (v1.5.0-unified): Multitrack & Virtual Soundcheck Player (CPU 11 -> SPSC -> CPU 4-9) */
    uint8_t  mt_state;               /* 0=STOPPED, 1=PLAYING, 2=PAUSED, 3=LOADING */
    uint8_t  mt_mode;                /* 0=OFF, 1=VIRTUAL_SOUNDCHECK, 2=DIRECT_LAN_SPLIT */
    uint8_t  mt_pin_to_ram;          /* 0=XFS Linear Stream, 1=Pinned in ECC RAM */
    uint8_t  mt_loop_enabled;        /* 0=off, 1=on */
    uint16_t mt_channels;            /* 0..256 active tracks in loaded session */
    uint16_t mt_lan_offset;          /* Channel offset 0..255 for DIRECT_LAN_SPLIT */
    int16_t  mt_trim_db_x10;         /* -240..+120 (-24.0..+12.0 dB) */
    uint16_t mt_reserved0;
    uint32_t mt_sample_rate;         /* 48000 */
    uint32_t mt_underruns;           /* SPSC ring underruns during playback */
    uint32_t mt_job_done_id;         /* Monotonic completed CPU-11 ingest job ID */
    uint32_t mt_job_err;             /* 0=OK, non-zero=error code */
    uint64_t mt_pos_frame;           /* Current playhead frame */
    uint64_t mt_total_frames;        /* Total frames in session */
    uint64_t mt_loop_a_frame;        /* A-B loop start frame */
    uint64_t mt_loop_b_frame;        /* A-B loop end frame (0 = total_frames) */
    uint64_t mt_ram_bytes;           /* Bytes pinned in ECC RAM (if mt_pin_to_ram == 1) */
    char     mt_session_id[48];
    char     mt_title[48];

    /* Stage ChronoFX 50-Plugin Zero-Latency Rack Snapshot (64 ch x 4 slots) & 16-Bus 0-smp IEM DSP */
    struct {
        uint16_t capsule_id;    /* 0 = empty, 1..50 = ChronoFX capsule */
        uint8_t  bypassed;      /* 0 = active, 1 = bypassed */
        uint8_t  preset_index;  /* 0..7 */
        int32_t  param_x1000[4];/* 4 parameters * 1000 */
    } cfx_slots[CHRONO_CFX_STAGE_CHANNELS][CHRONO_CFX_SLOTS_PER_CH];

    struct {
        uint8_t eq_on;
        uint8_t comp_on;
        uint8_t reverb_on;
        uint8_t limiter_on;
        int16_t low_db_x10;
        int16_t mid_db_x10;
        int16_t high_db_x10;
        int16_t comp_thresh_x10;
        int16_t reverb_mix_pct;
        int16_t width_pct;      /* 0..200 (100 = normal stereo) */
        int16_t ceiling_db_x10; /* e.g. -10 = -1.0 dBFS */
        int16_t reserved_pad;
    } iem_bus_dsp[CHRONO_MAX_AUX_BUSES];

    /* Simple 1-Click Quick On-Air Broadcast State (Step 1 -> CrossLink Studio Auto-Discovery) */
    uint8_t  quick_air_active;       /* 0 = standby, 1 = actively broadcasting 1..N ch to LAN */
    uint8_t  quick_air_source;       /* 0 = ALSA physical console/card, 1 = Builtin Ensemble MT, 2 = Session/Vault MT */
    uint16_t quick_air_channels;     /* Active channel count 1..256 (default 64) */
    uint32_t quick_air_subscribers;  /* Count of active CrossLink Studio LAN subscribers */
    char     quick_air_label[64];    /* UTF-8 summary, e.g. "Мультитрек • 64 канали" */
} ChronoAudioState;

/* Lock-Free SPSC Remote PFL Encoded ULAC-256 Stereo Frame Slot (2048 bytes) */
typedef struct CHRONO_ALIGN64 ChronoPflSlot {
    uint64_t frame_seq;
    uint32_t sample_rate;
    uint16_t frame_samples;        /* 96 samples (2.0 ms @ 48 kHz) */
    uint16_t encoded_len;          /* Bytes in payload[0..encoded_len-1] */
    uint8_t  profile;              /* 0..3 */
    uint8_t  src_type;             /* ChronoPflSourceType */
    uint16_t src_idx;
    uint8_t  reserved[28];
    uint8_t  payload[CHRONO_PFL_MAX_FRAME_BYTES];
} ChronoPflSlot;

/* 64-Byte Cache-Line Aligned Lock-Free Command Slot (Control -> RT) */
typedef struct CHRONO_ALIGN64 ChronoCommandSlot {
    CHRONO_ATOMIC(uint64_t) seq;   /* Vyukov slot sequence number */
    uint16_t opcode;               /* ChronoCmdOpcode */
    uint8_t  actor_role;           /* 1=Admin, 2=Engineer, 3=Talent, 4=Observer */
    uint8_t  actor_aux_bus;        /* 0 or 1..16 */
    uint32_t flags;
    uint64_t issued_mono_ns;
    uint32_t param_u32[4];
    int32_t  param_i32[4];
} ChronoCommandSlot;

/* Structured Audit / System Event Slot */
typedef struct CHRONO_ALIGN64 ChronoEventEntry {
    CHRONO_ATOMIC(uint64_t) seq;   /* Monotonic event ID (1-based; 0 = empty) */
    uint64_t timestamp_unix_ms;
    uint8_t  level;                /* ChronoEventLevel */
    uint8_t  reserved[7];
    char     tag[24];              /* e.g. "NET_AUTO_ROLLBACK", "OTA_FLASH", "RBAC" */
    char     message[144];
} ChronoEventEntry;

/* Master Shared Memory Segment (/dev/shm/chrono_bus_v1) */
typedef struct CHRONO_ALIGN64 ChronoSharedBus {
    /* Cache Line 0: Immutable Magic & Layout Header */
    uint64_t magic;
    uint32_t version;
    uint32_t total_bytes;
    uint64_t created_mono_ns;
    uint32_t cmd_capacity;
    uint32_t evt_capacity;
    uint8_t  header_pad[32];

    /* Cache Line 1: System Telemetry SeqLock (written by chrono_remoted on Cores 0-1) */
    CHRONO_ALIGN64 CHRONO_ATOMIC(uint64_t) telemetry_seq;
    uint8_t  seqlock_pad[56];
    CHRONO_ALIGN64 ChronoTelemetryFrame telemetry;

    /* Audio & Tandem Split SeqLock (written by chrono_audiod on Cores 4-9) */
    CHRONO_ALIGN64 CHRONO_ATOMIC(uint64_t) audio_seq;
    uint8_t  audio_seq_pad[56];
    CHRONO_ALIGN64 ChronoAudioState audio;

    /* Lock-Free SPSC Remote PFL ULAC-256 Ring (chrono_audiod -> chrono_remoted) */
    CHRONO_ALIGN64 CHRONO_ATOMIC(uint64_t) pfl_write_pos;
    uint8_t  pfl_w_pad[56];
    CHRONO_ALIGN64 CHRONO_ATOMIC(uint64_t) pfl_read_pos;
    uint8_t  pfl_r_pad[56];
    CHRONO_ALIGN64 ChronoPflSlot pfl_ring[CHRONO_PFL_RING_CAPACITY];

    /* Per-Core Direct RT Jitter Mailboxes (Cores 0..15) */
    CHRONO_ALIGN64 ChronoRtJitterCell rt_jitter[CHRONO_MAX_CORES];

    /* Lock-Free Command Ring Head/Tail & Slots (Control -> RT) */
    CHRONO_ALIGN64 CHRONO_ATOMIC(uint64_t) cmd_enqueue_pos;
    uint8_t  cmd_enq_pad[56];
    CHRONO_ALIGN64 CHRONO_ATOMIC(uint64_t) cmd_dequeue_pos;
    uint8_t  cmd_deq_pad[56];
    CHRONO_ALIGN64 ChronoCommandSlot cmd_ring[CHRONO_CMD_RING_CAPACITY];

    /* Lock-Free Event Log Write Cursor & Ring */
    CHRONO_ALIGN64 CHRONO_ATOMIC(uint64_t) evt_write_seq;
    uint8_t  evt_pad[56];
    CHRONO_ALIGN64 ChronoEventEntry evt_ring[CHRONO_EVT_RING_CAPACITY];
} ChronoSharedBus;

#ifdef __cplusplus
static_assert(sizeof(ChronoCommandSlot) == 64, "ChronoCommandSlot must be 64 bytes");
static_assert(sizeof(ChronoEventEntry) == 192, "ChronoEventEntry must be 192 bytes");
static_assert(sizeof(ChronoRtJitterCell) == 128, "ChronoRtJitterCell must be 128 bytes (2x cacheline pair)");
static_assert(sizeof(ChronoPflSlot) == 2048, "ChronoPflSlot must be 2048 bytes");
static_assert(alignof(ChronoSharedBus) == 64, "ChronoSharedBus must be 64-byte aligned");
static_assert(std::atomic<uint64_t>::is_always_lock_free, "uint64_t atomics must be hardware lock-free");

/* Wait-free System Telemetry SeqLock Helpers */
inline void chrono_seqlock_write_begin(ChronoSharedBus *bus, const ChronoTelemetryFrame &frame) noexcept {
    uint64_t s = bus->telemetry_seq.load(std::memory_order_relaxed);
    bus->telemetry_seq.store(s + 1ULL, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_acq_rel);
    bus->telemetry = frame;
    std::atomic_thread_fence(std::memory_order_acq_rel);
    bus->telemetry_seq.store(s + 2ULL, std::memory_order_release);
}

inline bool chrono_seqlock_read(const ChronoSharedBus *bus, ChronoTelemetryFrame &out, uint32_t max_spins = 64) noexcept {
    for (uint32_t i = 0; i < max_spins; ++i) {
        uint64_t s1 = bus->telemetry_seq.load(std::memory_order_acquire);
        if ((s1 & 1ULL) != 0ULL) continue;
        out = bus->telemetry;
        std::atomic_thread_fence(std::memory_order_acquire);
        uint64_t s2 = bus->telemetry_seq.load(std::memory_order_acquire);
        if (s1 == s2) return true;
    }
    return false;
}

/* Wait-free Audio & Tandem Split SeqLock Helpers */
inline void chrono_audio_write(ChronoSharedBus *bus, const ChronoAudioState &st) noexcept {
    uint64_t s = bus->audio_seq.load(std::memory_order_relaxed);
    bus->audio_seq.store(s + 1ULL, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_acq_rel);
    bus->audio = st;
    std::atomic_thread_fence(std::memory_order_acq_rel);
    bus->audio_seq.store(s + 2ULL, std::memory_order_release);
}

inline bool chrono_audio_read(const ChronoSharedBus *bus, ChronoAudioState &out, uint32_t max_spins = 64) noexcept {
    for (uint32_t i = 0; i < max_spins; ++i) {
        uint64_t s1 = bus->audio_seq.load(std::memory_order_acquire);
        if ((s1 & 1ULL) != 0ULL) continue;
        out = bus->audio;
        std::atomic_thread_fence(std::memory_order_acquire);
        uint64_t s2 = bus->audio_seq.load(std::memory_order_acquire);
        if (s1 == s2) return true;
    }
    return false;
}

/* Lock-free SPSC Remote PFL Frame Push (chrono_audiod RT/encoder producer) */
inline bool chrono_pfl_push(ChronoSharedBus *bus, const ChronoPflSlot &slot_in) noexcept {
    uint64_t w = bus->pfl_write_pos.load(std::memory_order_relaxed);
    uint64_t r = bus->pfl_read_pos.load(std::memory_order_acquire);
    if ((w - r) >= CHRONO_PFL_RING_CAPACITY) {
        return false; /* Consumer slow; drop oldest/skip without blocking RT! */
    }
    bus->pfl_ring[w & (CHRONO_PFL_RING_CAPACITY - 1U)] = slot_in;
    bus->pfl_write_pos.store(w + 1ULL, std::memory_order_release);
    return true;
}

/* Lock-free SPSC Remote PFL Frame Pop (chrono_remoted WebSocket consumer) */
inline bool chrono_pfl_pop(ChronoSharedBus *bus, ChronoPflSlot &slot_out) noexcept {
    uint64_t r = bus->pfl_read_pos.load(std::memory_order_relaxed);
    uint64_t w = bus->pfl_write_pos.load(std::memory_order_acquire);
    if (r == w) return false;
    /* If reader lagged behind by > 8 frames, jump forward to stay live low-latency */
    if ((w - r) > 8ULL) {
        r = w - 2ULL;
    }
    slot_out = bus->pfl_ring[r & (CHRONO_PFL_RING_CAPACITY - 1U)];
    bus->pfl_read_pos.store(r + 1ULL, std::memory_order_release);
    return true;
}

/* Lock-free Vyukov Bounded MPSC Command Enqueue (0 mutexes, strictly bounded retries — zero infinite spin) */
inline bool chrono_cmd_enqueue(ChronoSharedBus *bus, const ChronoCommandSlot &cmd_in) noexcept {
    if (!bus) return false;
    uint64_t pos = bus->cmd_enqueue_pos.load(std::memory_order_relaxed);
    for (uint32_t attempt = 0; attempt < 64U; ++attempt) {
        ChronoCommandSlot &slot = bus->cmd_ring[pos & (CHRONO_CMD_RING_CAPACITY - 1U)];
        uint64_t seq = slot.seq.load(std::memory_order_acquire);
        intptr_t dif = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos);
        if (dif == 0) {
            if (bus->cmd_enqueue_pos.compare_exchange_weak(pos, pos + 1ULL, std::memory_order_relaxed)) {
                slot.opcode         = cmd_in.opcode;
                slot.actor_role     = cmd_in.actor_role;
                slot.actor_aux_bus  = cmd_in.actor_aux_bus;
                slot.flags          = cmd_in.flags;
                slot.issued_mono_ns = cmd_in.issued_mono_ns;
                for (int k = 0; k < 4; ++k) {
                    slot.param_u32[k] = cmd_in.param_u32[k];
                    slot.param_i32[k] = cmd_in.param_i32[k];
                }
                slot.seq.store(pos + 1ULL, std::memory_order_release);
                return true;
            }
        } else if (dif < 0) {
            return false; /* Queue full */
        } else {
            uint64_t next_pos = bus->cmd_enqueue_pos.load(std::memory_order_relaxed);
            if (next_pos == pos) return false;
            pos = next_pos;
        }
    }
    return false;
}

/* Lock-free Bounded Command Dequeue (RT Consumer, strictly bounded retries) */
inline bool chrono_cmd_dequeue(ChronoSharedBus *bus, ChronoCommandSlot &cmd_out) noexcept {
    if (!bus) return false;
    uint64_t pos = bus->cmd_dequeue_pos.load(std::memory_order_relaxed);
    for (uint32_t attempt = 0; attempt < 64U; ++attempt) {
        ChronoCommandSlot &slot = bus->cmd_ring[pos & (CHRONO_CMD_RING_CAPACITY - 1U)];
        uint64_t seq = slot.seq.load(std::memory_order_acquire);
        intptr_t dif = static_cast<intptr_t>(seq) - static_cast<intptr_t>(pos + 1ULL);
        if (dif == 0) {
            if (bus->cmd_dequeue_pos.compare_exchange_weak(pos, pos + 1ULL, std::memory_order_relaxed)) {
                cmd_out.opcode         = slot.opcode;
                cmd_out.actor_role     = slot.actor_role;
                cmd_out.actor_aux_bus  = slot.actor_aux_bus;
                cmd_out.flags          = slot.flags;
                cmd_out.issued_mono_ns = slot.issued_mono_ns;
                for (int k = 0; k < 4; ++k) {
                    cmd_out.param_u32[k] = slot.param_u32[k];
                    cmd_out.param_i32[k] = slot.param_i32[k];
                }
                slot.seq.store(pos + CHRONO_CMD_RING_CAPACITY, std::memory_order_release);
                return true;
            }
        } else if (dif < 0) {
            return false; /* Queue empty */
        } else {
            uint64_t next_pos = bus->cmd_dequeue_pos.load(std::memory_order_relaxed);
            if (next_pos == pos) return false;
            pos = next_pos;
        }
    }
    return false;
}
#endif /* __cplusplus */

#endif /* CHRONO_SHM_H */
