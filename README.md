# Ascon-AEAD128 on FPGA for Secure Real-Time Audio Communication

![HDL](https://img.shields.io/badge/HDL-SystemVerilog-blue)
![FPGA](https://img.shields.io/badge/FPGA-Zybo%20Z7--10-red)
![Simulation](https://img.shields.io/badge/Simulation-Vivado%20XSim-orange)
![Standard](https://img.shields.io/badge/NIST-SP%20800--232%20(Ascon--AEAD128)-green)
![KAT](https://img.shields.io/badge/Official%20KAT-1089%2F1089%20pass-brightgreen)
![Status](https://img.shields.io/badge/Status-In%20progress-yellow)

A byte-serial, iterative **Ascon-AEAD128** authenticated-encryption core in **SystemVerilog**,
built as a Final Year Project (BS Computer Engineering, COMSATS University Islamabad). Target: a
point-to-point encrypted voice link between two **Zybo Z7-10** boards (capture → encrypt →
Ethernet → verify/decrypt → playback), with **ML-KEM** (NIST FIPS 203) key exchange planned as a
later phase.

> **Current state:** the encryption core implements the **NIST SP 800-232 Ascon-AEAD128**
> configuration (128-bit rate, p8 data rounds, p12 init/final, little-endian) and passes the
> **full official known-answer set (1,089 vectors)** in XSim. Synthesis is complete for the
> current revision; implementation results below are from the prior revision and are being
> re-reported. Decryption, the audio codec interface, Ethernet and ML-KEM are not yet implemented.

---

## Table of Contents

1. [Overview](#1-overview)
2. [Why Ascon?](#2-why-ascon)
3. [System Architecture](#3-system-architecture)
4. [Cipher Parameters (NIST SP 800-232 Ascon-AEAD128)](#4-cipher-parameters-nist-sp-800-232-ascon-aead128)
5. [RTL Architecture](#5-rtl-architecture)
6. [Module Descriptions](#6-module-descriptions)
7. [Top-Level Interface and Usage](#7-top-level-interface-and-usage)
8. [Finite State Machines](#8-finite-state-machines)
9. [Serial Permutation Engine and Timing](#9-serial-permutation-engine-and-timing)
10. [Verification](#10-verification)
11. [FPGA Implementation Results](#11-fpga-implementation-results)
12. [Design Considerations](#12-design-considerations)
13. [Limitations and Pending Work](#13-limitations-and-pending-work)
14. [Project Status and Roadmap](#14-project-status-and-roadmap)
15. [Tools and Technologies](#15-tools-and-technologies)
16. [Repository Structure](#16-repository-structure)
17. [Getting Started](#17-getting-started)
18. [References](#18-references)
19. [Team and Acknowledgements](#19-team-and-acknowledgements)

---

## 1. Overview

Real-time audio is latency-sensitive: any noticeable delay ruins the experience. This project
builds the chain for a secure voice link on FPGA:

1. Capture audio on the transmitter board (SSM2603 codec over I²S).
2. Encrypt and authenticate each audio frame in hardware with Ascon-AEAD128.
3. Send ciphertext + authentication tag to the second board over Ethernet.
4. Verify the tag, decrypt, and play the recovered audio.
5. *(Later phase)* Establish the session key with **ML-KEM** instead of a pre-shared key.

Keeping the cipher in dedicated hardware gives predictable low latency and leaves the processor
free.

### Objectives

- Implement Ascon-AEAD128 encryption/decryption in SystemVerilog and verify it on FPGA.
- Build the real-time audio link and measure end-to-end latency, resource use and audio quality.
- Integrate ML-KEM key establishment with the AEAD core.

---

## 2. Why Ascon?

The project originally planned AES + ECC. After a literature review and a C implementation of
AES, the design moved to the NIST-standardised lightweight AEAD:

| Concern | AES + ECC (original) | Ascon-AEAD128 + ML-KEM (current) |
|---|---|---|
| Hardware cost | Larger area on a small FPGA | Compact permutation-based design |
| Authentication | Needs a mode such as GCM | Built into the AEAD construction |
| Standardisation | Established | NIST SP 800-232 lightweight-crypto standard |
| Quantum resistance | ECC key exchange not quantum-safe | ML-KEM (FIPS 203) is the PQC KEM standard |

---

## 3. System Architecture

Planned end-to-end system (dashed blocks not yet implemented):

```mermaid
flowchart LR
    subgraph TX["Board A: Transmitter (Zybo Z7-10)"]
        MIC["Mic / line-in"] --> CODECA["SSM2603 codec"]
        CODECA -->|"I2S"| ENC["Ascon-AEAD128 encrypt"]
        ENC --> ETHA["Ethernet"]
    end
    subgraph RX["Board B: Receiver (Zybo Z7-10)"]
        ETHB["Ethernet"] --> DEC["Ascon-AEAD128 decrypt + verify tag"]
        DEC -->|"I2S"| CODECB["SSM2603 codec"]
        CODECB --> HP["Headphones"]
    end
    ETHA -->|"ciphertext + tag"| ETHB
    KEM["ML-KEM key exchange (planned)"] -.-> ENC
    KEM -.-> DEC
    classDef planned stroke-dasharray: 5 5;
    class MIC,CODECA,ETHA,ETHB,CODECB,HP,KEM,DEC planned;
```

**Implemented so far:** the Ascon-AEAD128 encryption core (`ascon_top` + sub-modules), a C
reference model (`c_reference/`), and a Vivado XSim verification environment with the official
KAT regression.

---

## 4. Cipher Parameters (NIST SP 800-232 Ascon-AEAD128)

The core implements the **NIST SP 800-232 Ascon-AEAD128** algorithm, which is based on the
ASCON-128a construction (128-bit rate). Per the standard: *"the rate and capacity of
Ascon-AEAD128 are 128 and 192 bits, respectively."*

| Parameter | Value |
|---|---|
| State size | 320 bits (five 64-bit words `S0`…`S4`) |
| Key / Nonce / Tag | 128 bits each |
| Rate / Capacity | 128 bits / 192 bits (two 64-bit words per permutation) |
| Init / finalisation | 12-round permutation (Ascon-p[12]) |
| Data processing | 8-round permutation (Ascon-p[8]) |
| IV constant | `64'h00001000808c0001` (Appendix B: v=1, a=12, b=8, t=128, r/8=16) |
| Byte order | Little-endian (Appendix A) |

**Operation phases (as implemented in `ascon_top`):**

1. **Initialisation:** `S ← IV ‖ K ‖ N`; run Ascon-p[12]; XOR key into the last 128 bits
   (`S3, S4`).
2. **Associated data:** absorb 128-bit blocks (as two 64-bit words `S0, S1`) with Ascon-p[8]
   between blocks; pad the final partial block; apply the domain-separation bit
   `S4 ^= 0x8000000000000000` at the AD/PT boundary.
3. **Plaintext:** XOR each 128-bit block with the rate (`S0, S1`) to produce ciphertext,
   Ascon-p[8] between full blocks; pad the final partial block.
4. **Finalisation:** XOR key into `S2, S3`; run Ascon-p[12]; output tag `T = S[192:319] ⊕ K`
   (i.e. from `S3, S4`).

Each permutation round = round-constant addition (`S2 ^= c_i`) + 5-bit substitution (byte-serial
across the five words) + linear diffusion (per-word rotate/XOR). The rotation constants
(19/28, 61/39, 1/6, 10/17, 7/41) are applied to the 64-bit integer word representation exactly
as in SP 800-232 §3.4; little-endian byte order is handled in the padder and absorption path,
not by reordering the rotations.

---

## 5. RTL Architecture

```mermaid
flowchart TB
    IN["data_in, data_bytes,<br/>data_valid, data_is_ad, data_last"] --> TOP
    KN["start, key_0/1, nonce_0/1"] --> TOP
    subgraph TOP["ascon_top: AEAD controller FSM + 320-bit state"]
        PAD["ascon_padder<br/>partial-word padding"]
        subgraph PERM["ascon_permutation: serial round engine"]
            PS["ascon_pS<br/>S-box, 1 byte-slice per cycle"]
            PL["ascon_pL<br/>linear diffusion, 64-bit words"]
        end
    end
    TOP --> OUT["cipher_out / cipher_valid<br/>tag_out / tag_valid / done"]
```

Message-level control (`ascon_top`) is separated from round-level processing
(`ascon_permutation`). The top module owns the 320-bit state and handshakes with the permutation
via `start`/`done`; the permutation keeps a working copy of the state during a round sequence.

---

## 6. Module Descriptions

| Module | File | Function |
|---|---|---|
| `ascon_top` | `Ascon.srcs/sources_1/new/ascon_top.sv` | AEAD controller: 320-bit state, phase sequencing, I/O handshakes |
| `ascon_permutation` | `Ascon.srcs/sources_1/new/ascon_permutation.sv` | Serial iterative round engine; round constant, byte-serial S-box, linear layer; p12/p8 schedules |
| `ascon_pS` | `Ascon.srcs/sources_1/new/ascon_pS.sv` | Combinational 5-bit S-box on one byte-slice across the five words |
| `ascon_pL` | `Ascon.srcs/sources_1/new/ascon_pL.sv` | Combinational linear diffusion (rotation pairs 19/28, 61/39, 1/6, 10/17, 7/41) |
| `ascon_padder` | `Ascon.srcs/sources_1/new/ascon_padder.sv` | Little-endian partial-word padding: `y = x ⊕ (1 ≪ 8n)` per SP 800-232 App. A.2 |

---

## 7. Top-Level Interface and Usage

### Ports of `ascon_top`

| Port | Dir | Width | Description |
|---|---|---|---|
| `clk` | in | 1 | System clock |
| `rst_n` | in | 1 | Asynchronous, active-low reset |
| `start` | in | 1 | Begin a transaction (accepted in `IDLE`) |
| `ready` | out | 1 | High while idle |
| `done` | out | 1 | Pulses when tag available |
| `key_0`, `key_1` | in | 64 each | 128-bit key (stable until `done`) |
| `nonce_0`, `nonce_1` | in | 64 each | 128-bit nonce |
| `data_in` | in | 64 | One 64-bit half of a 128-bit rate block |
| `data_bytes` | in | 4 | Valid bytes in `data_in` (last word) |
| `data_valid` | in | 1 | `data_in` valid |
| `data_is_ad` | in | 1 | 1 = associated data, 0 = plaintext |
| `data_last` | in | 1 | Last word of current data class |
| `data_ready` | out | 1 | Core can accept a word |
| `cipher_out` | out | 64 | Ciphertext word |
| `cipher_valid` | out | 1 | One-cycle pulse per ciphertext word |
| `tag_out` | out | 128 | Authentication tag |
| `tag_valid` | out | 1 | Tag valid |

There is **no decrypt port** in the current RTL; encryption only.

### Typical encryption sequence

1. Apply `key_*`, `nonce_*`; pulse `start` while `ready` high.
2. Send AD words (`data_is_ad=1`, two 64-bit words per 128-bit block, `data_last` on final);
   skip AD if none.
3. Send plaintext words (`data_is_ad=0`), setting `data_last`/`data_bytes` on the final word.
4. Collect `cipher_out` on `cipher_valid`.
5. Read `tag_out` on `tag_valid`/`done`.

---

## 8. Finite State Machines

### Top-level controller (`ascon_top`, rate-128 control flow)

```mermaid
stateDiagram-v2
    [*] --> IDLE
    IDLE --> INIT_START: start
    INIT_START --> INIT_RUN: launch p12
    INIT_RUN --> AD_WORD0: perm done, XOR key into S3,S4
    AD_WORD0 --> AD_WORD1: AD word, not last
    AD_WORD0 --> AD_START: AD word, last (pad if partial)
    AD_WORD0 --> PT_WORD0: no AD, plaintext first
    AD_WORD1 --> AD_START: second AD word
    AD_START --> AD_PERM: launch p8
    AD_PERM --> AD_WORD0: more AD
    AD_PERM --> AD_EXTRA_PAD: full final AD block
    AD_EXTRA_PAD --> AD_PERM: padding block
    AD_PERM --> PT_WORD0: AD finished (domain sep)
    PT_WORD0 --> PT_WORD1: word, not last
    PT_WORD0 --> FINAL_START: last word (pad if partial)
    PT_WORD1 --> PT_START: word
    PT_WORD1 --> FINAL_START: last partial word
    PT_START --> PT_PERM: launch p8
    PT_PERM --> PT_WORD0: more plaintext
    PT_PERM --> PT_EXTRA_PAD: full final block
    PT_EXTRA_PAD --> FINAL_START: XOR key into S2,S3
    FINAL_START --> FINAL_RUN: launch p12
    FINAL_RUN --> DONE: perm done
    DONE --> IDLE
```

The controller handles full/partial final words via `data_bytes`/`data_last`, selects p12 for
init/final and p8 for data, inserts an extra padding block when the final block is exactly full,
and applies the AD/PT domain-separation bit.

### Permutation engine (`ascon_permutation`)

```mermaid
stateDiagram-v2
    [*] --> S_IDLE
    S_IDLE --> S_PS_SHIFT: start (load state)
    S_PS_SHIFT --> S_PS_SHIFT: byte_cnt < 7
    S_PS_SHIFT --> S_PL_STEP: byte_cnt = 7
    S_PL_STEP --> S_PS_SHIFT: more rounds
    S_PL_STEP --> S_DONE: last round
    S_DONE --> S_IDLE: start low
```

---

## 9. Serial Permutation Engine and Timing

Rather than a full 320-bit S-box layer, the engine processes **one byte-slice of all five words
per clock** and rotates the state by one byte each cycle:

- **Substitution:** 8 clocks/round; round constant injected on the first slice (low byte of `S2`).
- **Linear layer:** 1 clock/round (five 64-bit words in parallel).
- After 8 slices the byte order returns to its starting position.

| Operation | Rounds | Clocks/round | Approx. clocks* |
|---|---|---|---|
| Init / final (p12) | 12 | 9 | ~108 |
| Data block (p8) | 8 | 9 | ~72 |

\* Excludes state-load and handshake overhead; take exact figures from simulation.

**Back-of-envelope throughput (unmeasured):** a 128-bit block ≈ 75–80 clocks →
`128 × f_clk / 78`. At 10 MHz ≈ 16 Mbit/s, above the worst-case audio rate of
2.304 Mbit/s (48 kHz × 24-bit × 2). Real figures will be reported once measured.

---

## 10. Verification

| Level | Method | Status |
|---|---|---|
| C reference model | `c_reference/`, checked against official Ascon vectors | ✅ Done |
| **Official NIST LWC KAT** | `tb_kat` over `sim/test_vectors/kat.mem`, regenerated from the official Ascon reference `LWC_AEAD_KAT_128_128.txt` | ✅ **1,089 / 1,089 pass** |
| Coverage | Full 0–32 × 0–32 message/AD length grid: empty AD, empty plaintext, partial final words, AD/PT transitions | ✅ Covered |
| RTL directed | `tb_ascon` top-level handshake/phase test | ✅ Done |
| Hardware | Synthesis on Zybo Z7-10 (current revision) | ✅ Done |
| Hardware | Implementation / timing / power (current revision) | 🔄 Re-run pending |
| Full system | Two-board audio loopback | ⏳ Planned |

The regression log is committed at `docs/kat_log.txt` (XSim console, 1,089 passed / 0 failed).
Vector count and coverage are taken from that log. The KAT set is the official Ascon reference
vectors for Ascon-AEAD128 (the SP 800-232 / ASCON-128a construction), consistent with the
RTL parameters in §4.

### Testbenches

| Testbench | Purpose |
|---|---|
| `Ascon.srcs/sim_1/new/tb_ascon.sv` (`tb_ascon`) | Directed top-level test |
| `Ascon.srcs/sim_1/new/tb_ascon2.sv` (`tb_kat`) | Official known-answer regression (1,089 vectors) |

---

## 11. FPGA Implementation Results

**Board:** Digilent Zybo Z7-10 (Zynq-7000, XC7Z010). **Tool:** Vivado.

### Post-synthesis, current revision (`ascon_top`)

| Resource | `ascon_top` | `ascon_permutation` | Device | Util. |
|---|---|---|---|---|
| Slice LUTs | 1,308 | 1,009 | 17,600 | 7.43% |
| Slice registers | 730 | 335 | 35,200 | 2.07% |
| Bonded IOB | 527 | 0 | 100 | (standalone artifact) |
| BUFGCTRL | 1 | 0 | 32 | 3.13% |
| BRAM / DSP | 0 / 0 | 0 / 0 | – | 0% |

The serial permutation engine accounts for ~77% of the core's LUTs (1,009 of 1,308); the
remainder is the AEAD controller FSM and padder.

> The 527 bonded IOBs when `ascon_top` is synthesised standalone reflect its wide 64/128-bit
> ports, **not** a cost of the core; in the full system these connect to internal logic.

### Post-implementation, prior revision (Nov 2026 progress report)

| Metric | Value |
|---|---|
| LUTs | 1,424 (8.09%) |
| Flip-flops | 1,067 (3.03%) |
| WNS / WHS / WPWS | +5.521 ns / +0.134 ns / +4.500 ns |
| Failing endpoints | 0 / 2,106 |
| On-chip power | 0.127 W (0.035 dynamic + 0.092 static), medium confidence |

These figures predate the current revision and will be replaced once implementation is re-run.

---

## 12. Design Considerations

- **Area vs throughput:** one byte-slice per clock makes substitution logic ~1/8 of a fully
  parallel round, trading throughput for a small footprint suited to audio-rate data.
- **Hardware over software:** predictable low latency in the datapath.
- **Data-independent control flow:** fixed clocks per round regardless of data — a starting point
  for constant-time behaviour; formal side-channel evaluation is future work.
- **Handshake interface:** `valid`/`ready` + `start`/`done` wraps easily in AXI-Stream or a codec
  front-end.
- **Key stability:** key reused mid-transaction; hold `key_*` until `done`.
- **Async active-low reset** on all registers.

---

## 13. Limitations and Pending Work

- **Encryption only:** no decryption or tag-verification path yet; the receiver board is not
  implemented.
- **System integration pending:** Ethernet link, SSM2603/I²S codec interface, and ML-KEM key
  exchange are roadmap items, not present in the current RTL.
- **Implementation re-run:** post-implementation timing/power for the current revision pending.
- **On-board measurement:** throughput/latency figures are estimates until measured on hardware.
- **Side-channel evaluation:** not performed; constant-time control flow is a design intent, not
  a verified property.

---

## 14. Project Status and Roadmap

| Task | Status | Target |
|---|---|---|
| AES study + C implementation (ruled out) | ✅ | Aug 2026 |
| Literature review (Ascon, FPGA implementations) | ✅ | Aug 2026 |
| C reference model | ✅ | Aug 2026 |
| Ascon-AEAD128 encryption in SystemVerilog | ✅ | Oct 2026 |
| Spec-conformance audit vs NIST SP 800-232 (128-bit rate, p8, IV, little-endian, domain sep, key/tag positions) | ✅ | Dec 2026 |
| Official KAT re-run (1,089 vectors) + log committed | ✅ | Dec 2026 |
| Synthesis, current revision | ✅ | Dec 2026 |
| Implementation / timing / power re-run | 🔄 | Dec 2026 |
| Decryption + tag verification | 🔄 | – |
| Two-board Ethernet link | ⏳ | Jan 2027 |
| Audio codec (I²S) integration | ⏳ | Feb 2027 |
| Functional verification (codec + Ethernet) | ⏳ | Feb 2027 |
| ML-KEM key exchange | ⏳ | Apr 2027 |
| End-to-end system test | ⏳ | Apr 2027 |

---

## 15. Tools and Technologies

| Category | Tool |
|---|---|
| HDL | SystemVerilog |
| Simulation | Vivado XSim |
| FPGA | Digilent Zybo Z7-10 (Zynq-7000) |
| Synthesis/implementation | Vivado |
| Reference model | C |
| Audio codec | SSM2603 (I²S) |
| Cryptography | Ascon-AEAD128 (NIST SP 800-232), ML-KEM (FIPS 203, planned) |
| Version control | Git / GitHub |

---

## 16. Repository Structure

```
fpga-ascon-aead128-secure-audio/
├── Ascon.xpr                      # Vivado project (open this)
├── Ascon.srcs/
│   ├── sources_1/new/             # RTL
│   │   ├── ascon_top.sv
│   │   ├── ascon_permutation.sv
│   │   ├── ascon_pS.sv
│   │   ├── ascon_pL.sv
│   │   └── ascon_padder.sv
│   └── sim_1/new/                 # testbenches
│       ├── tb_ascon.sv
│       └── tb_ascon2.sv           # tb_kat (official KAT)
├── sim/test_vectors/kat.mem       # official Ascon AEAD128 KAT (1,089 vectors)
├── c_reference/                   # C model verified against official vectors
├── docs/
│   ├── kat_log.txt                # XSim regression log (1089/1089)
│   └── progress_report.pdf        # Turnitin cover pages removed
├── constraints/                   # .xdc (to be added)
├── LICENSE                        # MIT
├── .gitignore
└── README.md
```

Vivado-generated folders (`Ascon.cache`, `Ascon.runs`, `Ascon.sim`, …) are intentionally untracked.

---

## 17. Getting Started

### Simulation (Vivado XSim)

1. Open `Ascon.xpr`.
2. Ensure `sim/test_vectors/kat.mem` is added as a simulation source.
3. Set simulation top to `tb_kat` (official regression) or `tb_ascon` (directed).
4. Run Behavioral Simulation; expect `1089 passed / 0 failed` in the Tcl console.

### Synthesis

1. New project targeting Zybo Z7-10 (`xc7z010clg400-1`).
2. Add all files in `Ascon.srcs/sources_1/new/` as design sources.
3. Add constraints and run synthesis/implementation.

---

## 18. References

1. C. Dobraunig, M. Eichlseder, F. Mendel, M. Schläffer, "Ascon v1.2: Lightweight Authenticated
   Encryption and Hashing," *J. Cryptology*, 2021.
2. NIST, "Ascon-Based Lightweight Cryptography Standards for Constrained Devices," SP 800-232, 2025.
3. NIST, "Module-Lattice-Based Key-Encapsulation Mechanism Standard," FIPS 203, 2024.
4. H. Groß et al., "Suit up! Made-to-Measure Hardware Implementations of ASCON," *DSD*, 2015.
5. H. Groß et al., "Ascon hardware implementations and side-channel evaluation," *Microprocessors
   and Microsystems*, 2016.
6. A. R. Alharbi et al., "Evaluating Ascon Hardware on 7-Series FPGA Devices," *IEEE Access*, 2024.
7. M. Mirigaldi et al., "The Quest for Efficient ASCON Implementations," *Chips*, 2025.
8. Digilent, "Zybo Z7 Board Reference Manual," Rev. B, 2018.
9. Ascon team, official C reference + `LWC_AEAD_KAT_128_128.txt`, GitHub.

---

## 19. Team and Acknowledgements

**Final Year Project, BS Computer Engineering, COMSATS University Islamabad**

- Muhammad Umair Khan ([@umair608500](https://github.com/umair608500))
- Qazi M. Suleman Khalid
- Rohan Kiani

**Supervision:** Dr. Syed Saud Naqvi (Supervisor), Dr. Haroon Ahmed Khan (Co-Supervisor)

---

## License

MIT — see [`LICENSE`](LICENSE).
