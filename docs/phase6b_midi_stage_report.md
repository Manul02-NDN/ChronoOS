# ChronoOS v1.2.0-midi-stage (Phase 6B) Certification Report

**Release:** `ChronoOS v1.2.0-midi-stage` (`Linux 6.12.123-chrono-rt`, `PREEMPT_RT`, `musl` static userspace, `0` GPL/LGPL libraries)  
**Target Appliance:** Intel Xeon E5-2670 v3 (12 physical cores, `nosmt`, 64 GiB DDR4 ECC-REG `S4ECD4ED`, Huananzhi X99-QD4)  
**Dual-Machine HIL Bench:** ChronoOS Xeon Server (`<SERVER_IP>`) ↔ Windows Studio Host (`<CLIENT_IP>`)

---

## 1. Delivered Architecture

1. **Direct Library-Free USB `RawMIDI` (16 Ports) & Bidirectional `LAN MIDI Hub` ([`src/audiod/midi_io.hpp`](../src/audiod/midi_io.hpp), [`include/chrono/chrono_midi_net.h`](../include/chrono/chrono_midi_net.h)):**
   - Dedicated `CPU 2–3` (`SCHED_FIFO 86`) `epoll` scanner & I/O engine reading/writing `/dev/snd/midiC*D*` directly (`0` `LGPL libasound`).
   - Full MIDI 1.0 byte-stream state machine (`Running Status`, interleaved `System Real-Time 0xF8..0xFF`, safe `SysEx 0xF0..0xF7` skip, `Note On vel=0 -> Note Off` normalization).
   - Per-port `16 × 16 × 128` active-note & `CC64` sustain bitmap: unplugging a USB-MIDI cable immediately releases all held voices locally AND broadcasts emergency `Note Off` over the LAN MIDI Hub (`0` stuck notes).
   - **100% Wire-Compatible `LVSP v1 MIDI2` (`'L','V'`, 28-byte `PacketHeader`, `PacketType::kMidiFrame = 0x8`, Castagnoli `CRC32C` + 20-byte `MidiFrameHeader` + 12-byte `MidiEventPacket`)** on UDP `:50215` with `IP_TOS = 0xB8` (`DSCP 46 EF` / `WMM AC_VO`) and `2 MiB` socket buffers.
   - **1-to-Many Distribution:** LAN Multicast (`239.255.50.215:50215`, default `ON`) + up to `16` Unicast LAN/WAN peers (static `IP:Port` or dynamic `CMID` `HELLO / Subscribe`), backed by a **16-Event Redundancy Ring** (3x immediate transmission + 25 ms heartbeats) and **1024-Event Sliding-Window Deduplicator + Stream Epoch Reset**.
2. **Cross-Platform Client Virtual MIDI Port Bridge ([`src/tandem_client/chrono_lan_midi_bridge.cpp`](../src/tandem_client/chrono_lan_midi_bridge.cpp)):**
   - Native Windows AVX2 executable (`build/win_tandem/chrono_lan_midi_bridge.exe`, `199.7 KiB`, `/W4 /WX`) + `#ifdef __APPLE__` CoreMIDI support.
   - Implements `ClientDejitterQueue` (`Direct LAN` & `Audio-Synced` modes) and bridges bidirectionally between Xeon `:50215` and local OS virtual MIDI ports (`WinMM` loopback / `CoreMIDI`).
3. **256-Voice `ECC RAM` Multi-Sampler & `PolyBLEP VA / 4-Op FM` Synth ([`src/audiod/midi_synth_rack.hpp`](../src/audiod/midi_synth_rack.hpp)):**
   - Pre-allocated 256 stereo voices on Hard-RT `CPU 4–9` (`rt_alloc == 0`, `stage_lookahead == 0`, 2 ms anti-click voice stealing, exact sub-block `sample_offset [0..47]`).
   - **Engine A:** Multi-Out `.sfz + .wav` (`16/24/32-bit`) `mlock` ECC RAM Sampler with atomic RCU bank swap, `group / off_by` Hi-Hat/Cymbal choke, and boot-generated procedural `FactoryDrums` soundbank.
   - **Engine B:** `PolyBLEP VA + 4-Op FM` Synth (`FM EP`, `PolyBLEP Saw Lead`, `ZDF Ladder Bass`, `Stereo Strings/Pad`, `Tonewheel Organ`) + sample-accurate `Stage Metronome / Click` (`40..280 BPM`).
   - 16-slot MIDI Router + 64-slot `MIDI CC Mixer Binding & MIDI Learn`.
4. **Discrete Multi-Channel USB Audio Out (`2..64 ch`) & Auto Stereo Foldback ([`src/audiod/alsa_mmap_hal.cpp`](../src/audiod/alsa_mmap_hal.cpp), [`src/audiod/chrono_audiod.cpp`](../src/audiod/chrono_audiod.cpp)):**
   - `MidiStem 1..32` routed into Stage MixRack, `256-ch` Studio Split (`ch 225..256`), `260-ch RF64`, and discrete `USB Out 1..64` (`usb_out_patch[64]`) with automatic 2-ch stereo foldback (excluding `Click/Cue Only` stems).
5. **Control Plane & Web Console ([`src/remoted/chrono_remoted.cpp`](../src/remoted/chrono_remoted.cpp), [`src/remoted/webui_assets.hpp`](../src/remoted/webui_assets.hpp)):**
   - New REST API (`/api/v1/midi/state`, `/panic`, `/learn`, `/click`, `/lan/config`, `/lan/peer`, `/usb-out/patch`, streaming `/instruments/upload`, `ON AIR`-guarded `/devtools/midi/inject`) and **`MIDI, LAN Hub & USB Multi-Out`** Web UI tab (`0` CDN).

---

## 2. Build & Binary Verification

| Check | Result |
|---|---|
| `libulac256.a` 0-FP Audit (`check_no_fp.sh`) | **PASS** (`0` FP instructions) |
| `test_bit_identity` | **PASS** (`10/10` canonical SHA-256 match) |
| `test_wraparound_64` | **PASS** (`4/4` `2^32` wraparound checks) |
| Static `musl` linkage (`readelf -d`) | **PASS** (`0` `NEEDED` on all 5 daemons) |
| `chrono_os_v1.2.0.ota` (Ed25519 Signed) | `41,230,908 bytes` (`39.32 MiB`), OTA + Standby Slot Sync (`A` & `B`) **VERIFIED** |
| `chrono_os_v1.2.0_factory.img` (Ventoy/USB UEFI) | `100,663,296 bytes` (`96.00 MiB`), SHA-256 `a6c2b707...78273db` |

---

## 3. 7-Gate Dual-Machine Certification Results (`scripts/test_phase6b_midi_stage.py`)

| Gate | Description | Measured Result | Status |
|---|---|---|---|
| **Test 1** | RawMIDI Running Status, SysEx, Sub-Block Offset & MIDI Learn | `learn_last_cc=7`, `onset_err=0 samples`, `active_voices=2`, `fader_ch0=-3.4 dB`, `rt_alloc=0` | **PASS** |
| **Test 2** | Discrete 16-ch USB Multi-Out (`0.0` Crosstalk), 2-ch Foldback & Hi-Hat Choke (`46 -> 42`) | `Out1=-9.0 dB`, `Out2=-13.2 dB`, `Out8=-6.3 dB`, `Out10=-11.7 dB`, `Crosstalk(Out7)=-90.0 dB`, `HH_Open=-6.2 dB -> ChokedVoices=0`, `Foldback=True` | **PASS** |
| **Test 3** | Live Hot-Load `.sfz + 24-bit WAV` into ECC RAM (Atomic RCU Swap) | `sfz_rcu_gen 1->2`, `regions=2`, `76,800 B`, `Out1=-7.4 dB`, `rt_alloc=0` | **PASS** |
| **Test 4** | USB-MIDI Cable Unplug Mid-Chord (6 Notes + `CC64=127`) | `held=6 -> after_unplug=0`, `panics=1`, LAN bridge `rx=30`, `stuck_notes=0` | **PASS** |
| **Test 5** | Dual-Machine LAN MIDI Hub (Multicast + 2 Unicast + `5%` UDP Loss + Reverse `LAN -> Xeon`) | Mcast `32/32` (`dedup=678`, `stuck=0`, `ports=0b11`); Uni1/Uni2 `32/32` (`dedup=678`, `stuck=0`); Reverse `LAN->Xeon` `rx_ev 0->1`, `FM_EP_Out8=-12.1 dB` | **PASS** |
| **Test 6** | 30s 256-Voice Polyphony + 64-ch Stage DSP + 16-ch USB Out + `CPU 4–9` RT Jitter | `peak_voices=256`, `stolen=96`, `dsp_avg=364 µs`, `xruns=0`, `rt_alloc=0`, **`P99 = 3.30 µs`, `Max = 9.37 µs`** (`< 15.0 µs`) | **PASS** |
| **Test 7** | Factory Image `v1.2.0` + Clean Default `admin / admin` Login | `96.00 MiB` image valid, `admin / admin` (`suggest_credential_change=True`) | **PASS** |

### Per-Core Hard-RT Wakeup Jitter Under 256-Voice Polyphony + 64-ch DSP (30 s, `250 µs` interval)
- `CPU 4`: `Avg 2.79 µs` | `P99 3.30 µs` | **`Max 9.37 µs`**
- `CPU 5`: `Avg 2.37 µs` | `P99 2.60 µs` | **`Max 8.24 µs`**
- `CPU 6`: `Avg 2.45 µs` | `P99 2.70 µs` | **`Max 8.17 µs`**
- `CPU 7`: `Avg 2.49 µs` | `P99 2.80 µs` | **`Max 8.36 µs`**
- `CPU 8`: `Avg 2.49 µs` | `P99 2.70 µs` | **`Max 8.42 µs`**
- `CPU 9`: `Avg 2.32 µs` | `P99 2.50 µs` | **`Max 8.27 µs`**
