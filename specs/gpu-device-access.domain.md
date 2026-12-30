# GPU Device Access Domain

> **Responsibility:** Bring up a GPU, allocate its memory, submit work and wait for it, on Linux drivers or on bare metal.
> **Confidence:** firm; the published bare-metal contract is not the one in use.
> **Owns the motivating feature/change:** yes (candidate change chosen by this analysis, because none was named)

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| Device (g_gpu) | aggregate | opened NVIDIA device, channels and allocator | `00-engine/kernels/sm86/dense/nvrm.asm:47` |
| KFD client (g_kfd) | aggregate | AMD kernel-driver client and queue | `00-engine/kernels/gfx1032/kfd_consts.inc:142` |
| Launch descriptor (QMD) | value object | hardware record that starts one kernel | `00-engine/kernels/sm86/dense/nvrm.asm:841` |
| Driver table | value object | eight function pointers for a bare-metal driver | `00-engine/baremetal/hal/gpu_ops.inc:23` |
| PCI entry | value object | one supported card, 24 bytes | `00-engine/baremetal/hal/gpu_ops.inc:9` |
| Target profile | value object | build flags for one GPU family | `00-engine/targets/nvidia-ga10x.mk` |
| Layout oracle | service | checks firmware record layouts | `00-engine/baremetal/tests/oracle.py` |

**Implementation locations:** `00-engine/kernels/sm86/dense/nvrm.asm`, `00-engine/kernels/sm70/dense/nvrm.asm`, `00-engine/kernels/sm50/dense/nvrm_sm50.asm`, `00-engine/kernels/gfx1032/kfd.asm`, `00-engine/baremetal/hal/gpu_ops.inc`, `00-engine/baremetal/drivers/`, `00-engine/targets/`; checked by `00-engine/baremetal/tests/oracle.py` and `00-engine/baremetal/tests/bmb_audit.py`.

```ebnf
(* 3a: vocabulary *)
Vendor = "nvidia" | "amd" ;
GpuVa = u64 ;
Fence = semaphoreAddress , targetValue ;
WaitResult = "reached" | "timeout" ;
```

## 2. Interface & Contract Boundary Map

```mermaid
flowchart LR
    classDef aggregate fill:#ffe6cc,stroke:#d79b00,color:#000;
    classDef iface     fill:#dae8fc,stroke:#6c8ebf,color:#000;
    classDef contract  fill:#d5e8d4,stroke:#82b366,color:#000,stroke-dasharray:4 3;
    classDef event     fill:#fff2cc,stroke:#d6b656,color:#000;
    classDef external  fill:#f5f5f5,stroke:#999,color:#666;
    classDef gap       fill:#f8cecc,stroke:#b85450,color:#000,stroke-width:2px;

    subgraph DOMAIN["GPU Device Access (boundary)"]
        AG1["«aggregate» Device"]:::aggregate
        IN1(["«in» IN1 InitDevice"]):::iface
        IN2(["«in» IN2 Allocate"]):::iface
        IN3(["«in» IN3 WaitFence"]):::gap
        IN4(["«in» IN4 ProbeGpu"]):::iface
        IN5(["«in» IN5 DeviceOps · TARGET"]):::gap
        IN6(["«in» IN6 QueryTelemetry · TARGET"]):::gap
        OUT1(["«out» OUT1 KernelDriver"]):::iface
        OUT2(["«out» OUT2 StartEngine"]):::gap
        EV1[/"«event» EV1 DeviceFault · TARGET"/]:::gap
    end

    X1["External: GPU Inference Engines"]:::external
    X2["External: Bare-Metal Platform"]:::external
    X3["External: Operator Console & Agent"]:::external
    X4["External: Linux nvidia or amdkfd driver"]:::external

    X1 -->|calls| IN1 --> AG1
    X1 -->|calls| IN2 --> AG1
    X1 -->|calls| IN3 --> AG1
    X2 -->|calls| IN4 --> AG1
    X2 -->|calls| IN5 --> AG1
    X3 -->|calls| IN6 --> AG1
    AG1 --> OUT1 -->|"calls"| X4
    AG1 --> OUT2 -.->|"driver calls upward"| X1
    AG1 --> EV1 --> X1
    S1[("m1 and m2 driver globals")]:::gap
    X3 -.->|"reads and writes (VIOLATION)"| S1
    X2 -.->|"declares in state.inc"| S1

    C1{{"C1 · staged errors"}}:::contract -.governs.-> IN1
    C2{{"C2 · allocation result"}}:::contract -.governs.-> IN2
    C3{{"C3 · bounded wait · TARGET"}}:::gap -.governs.-> IN3
    C4{{"C4 · single driver table · TARGET"}}:::gap -.governs.-> IN5
    C5{{"C5 · one writer · TARGET"}}:::gap -.governs.-> AG1
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_InitDevice = "gpu_init" , "(" , cardIndex , ")" , "->" , ( "ok" | negativeStage ) ;   (* 00-engine/kernels/sm86/dense/nvrm.asm:1157 *)
IN2_Allocate = "gpu_alloc" , "(" , bytes , "," , flags , ")" , "->" , ( GpuVa | "0" ) ;   (* 00-engine/kernels/sm86/dense/nvrm.asm:425 *)
IN3_WaitFence = "gpu_wait_u64" , "(" , semaphore , "," , target , ")" , "->" , nothing or status, per copy ;   (* 00-engine/kernels/sm86/dense/nvrm.asm:735 *)
IN4_ProbeGpu = "gpu_probe" , "(" , ")" , "->" , driver runs the engine itself ;   (* 00-engine/baremetal/loader.asm:359 *)
(* TARGET: defined in 00-engine/baremetal/hal/gpu_ops.inc but only Polaris fills it and no caller uses it *)
IN5_DeviceOps = "gpu_ops_table" , "(" , probe , "," , init , "," , alloc , "," , dmaCopy , "," , submit , "," , wait , "," , fillLaunch , "," , telemetry , ")" , "->" , per slot ;   (* 00-engine/baremetal/hal/gpu_ops.inc:23 *)
(* TARGET: the console reads driver globals instead *)
IN6_QueryTelemetry = "query_telemetry" , "(" , flags , ")" , "->" , ( temperature , pState , memoryUse ) ;   (* 00-engine/baremetal/hal/gpu_ops.inc:31 *)
OUT1_KernelDriver = "ioctl" , "(" , deviceFile , "," , request , ")" , "->" , status ;   (* 00-engine/kernels/sm86/dense/nvrm.asm:1177 *)
OUT2_StartEngine = "ga102_run_qwen35" , "(" , ")" , "->" , returns when the engine exits ;   (* 00-engine/baremetal/drivers/nvidia_ga10x/ga10x_probe.inc:230 *)

(* 3c: events *)
(* TARGET: today a stalled fence spins, poisons the channel or exits, depending on the copy *)
EV1_DeviceFault = "DeviceFault" , "{" , fence , elapsed , channel , "}" ;   (* no source yet *)

(* 3d: contracts *)
C1 = governs IN1_InitDevice
     requires device file exists
     ensures failure names the stage ;
C2 = governs IN2_Allocate
     requires bytes > 0
     ensures GpuVa != 0 on success ;
(* TARGET: sm86 spins without a limit, sm70 stops after 3 s, sm50 after 10 s *)
C3 = governs IN3_WaitFence
     ensures result in ( "reached" , "timeout" )
     ensures elapsed <= limit ;
(* TARGET: callers use link names, an engine env block, an m3 env block and AMD functions *)
C4 = governs IN5_DeviceOps
     requires init returned ok
     invariant every bare-metal caller goes through the table ;
(* TARGET: the console writes the RM parameter buffer *)
C5 = governs AG1_Device
     invariant only Device Access writes driver state ;

(* 3e: aggregates *)
AG1_Device = PciEntry , { Channel } , VaAllocator , { Fence } ;
```

## 4. Aggregates

### AG1 · Device
- **Purpose:** one usable GPU.
- **Root / boundary:** `g_gpu`, `g_kfd`, or the `m1_*` and `m2_*` globals on bare metal.
- **Invariants enforced** (no contract holds for the root itself): staged start-up errors on Linux; the AMD client also checks address range and queue space (`00-engine/kernels/gfx1032/kfd.asm:647`).
- **Invariants leaking / unguarded:** the console writes the command buffer `m2_params` and calls driver functions (`00-engine/baremetal/ui/tui_hud.inc:824`). The NVIDIA client was not seen to check for a full ring (`00-engine/kernels/sm86/dense/nvrm.asm:672`).
- **Status:** fragmented: three unrelated state structs.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| NVIDIA Linux client | `00-engine/kernels/sm86/dense/nvrm.asm`, `00-engine/kernels/sm70/dense/nvrm.asm`, `00-engine/kernels/sm50/dense/nvrm_sm50.asm` | duplicated: sm86 and sm70 differ by 504 and 232 lines | one client with per-family tables |
| GPU temperature query | `00-engine/baremetal/ui/tui_hud.inc:824` | misplaced in the console | `query_telemetry` |
| USB model menu, model load, HTTP fetch | `00-engine/baremetal/drivers/nvidia_ga10x/ga10x_qwen35.inc:29` | misplaced in a driver | Bare-Metal Platform |
| Tokenizer and forward pass | `00-engine/baremetal/drivers/nvidia_ga10x/ga10x_m3.inc:480` | misplaced in a driver | engines and tokenizer |
| AMD client | `00-engine/kernels/gfx1032/kfd.asm` | correct: one source for three sets | unchanged |

## 6. Representative flow

Bare-metal start on an Ampere card.

```mermaid
sequenceDiagram
    autonumber
    participant L as loader.asm
    participant P as gpu_probe
    participant G as Firmware and MMU setup
    participant S as Driver globals
    participant E as Qwen engine
    participant H as HUD
    L->>P: probe after PCI scan
    P->>G: boot firmware, build page tables
    G->>S: store memory limits (persistence)
    P->>E: ga102_run_qwen35 with env block
    E->>P: submit and wait through env pointers
    H->>S: read memory use directly
    H->>P: m2_rm_control for temperature
```

- **Coupling points:** the driver starts the engine, and the HUD calls the driver, so dependencies run both ways.
- **Hidden dependencies:** the loader includes the GA10x files even for Polaris (`00-engine/baremetal/loader.asm:615`); env offsets are repeated in `00-engine/baremetal/qwen35/bm_qwen35_main.asm:77`.

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| GPU Inference Engines | link-time symbols, env blocks | both | four parallel interfaces |
| Operator Console & Agent | shared globals and direct call | that→this | bypasses the published table |
| Bare-Metal Platform | include order and shared globals | both | state declared in `00-engine/baremetal/state.inc` |

- **Data this domain OWNS:** device handles, address space, rings, memory accounting.
- **Data it only READS (owned elsewhere):** kernel code and launch buffers supplied by engines.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| The published driver table has no caller, and four interfaces run in parallel (red IN5, C4) | `00-engine/baremetal/hal/gpu_ops.inc:23`, `00-engine/baremetal/drivers/amd_polaris10/polaris_hal.inc:289` | high | Publish and use one table (§9) |
| Console code reads and writes driver state (red store, IN6, C5) | `00-engine/baremetal/ui/tui_hud.inc:824`, `00-engine/baremetal/ui/tui_hud.inc:1321`, `00-engine/baremetal/os/agent_harness.inc:982` | high | Serve it from `query_telemetry` |
| A fence that never arrives hangs the production sm86 engine; other copies differ (red IN3, C3, EV1) | `00-engine/kernels/sm86/dense/nvrm.asm:735`, `00-engine/kernels/sm70/dense/nvrm.asm:674` | high | One wait contract with a time limit |
| The driver starts the engine and hosts model menus (red OUT2) | `00-engine/baremetal/drivers/nvidia_ga10x/ga10x_probe.inc:230` | med | Return to the loader, which starts the engine |
| The driver template returns 0 where its comment says success is 1 | `00-engine/baremetal/drivers/template/driver.inc:18` | med | Fix the value or the comment |
| The porting guide says 32-byte PCI entries, the code uses 24 | `00-engine/PORTING_GPU.md:37`, `00-engine/baremetal/hal/gpu_ops.inc:15` | low | Correct the guide |

## 9. Target design

This is a **candidate change** picked by the analysis, since the request named no feature. It was picked because four domains meet at this boundary and the contract is already written down.

- **Placement decision:** extend this domain. The table exists in `00-engine/baremetal/hal/gpu_ops.inc:23`; it needs users, not a new boundary.
- **Target interfaces:** `(* TARGET *)` IN5 DeviceOps, one table reached by all bare-metal callers, and `(* TARGET *)` IN6 QueryTelemetry, which replaces UI reads of driver memory.
- **Aggregates / services involved:** the Device aggregate (AG1) is the only writer of driver state. A small device service publishes the active table after `init_hw` succeeds.
- **Events to emit / consume:** `(* TARGET *)` EV1 DeviceFault, raised when a fence times out, so that the engine and console react in the same way.

```mermaid
flowchart LR
    classDef iface fill:#dae8fc,stroke:#6c8ebf,color:#000;
    classDef aggregate fill:#ffe6cc,stroke:#d79b00,color:#000;
    classDef external fill:#f5f5f5,stroke:#999,color:#666;
    classDef event fill:#fff2cc,stroke:#d6b656,color:#000;
    UI["Operator Console"]:::external
    ENG["GPU Inference Engines"]:::external
    BOOT["Bare-Metal Platform"]:::external
    subgraph DEV["GPU Device Access (target state)"]
        IN5(["IN5 DeviceOps"]):::iface
        IN6(["IN6 QueryTelemetry"]):::iface
        AG1["Device"]:::aggregate
        EV1[/"EV1 DeviceFault"/]:::event
    end
    BOOT --> IN5
    ENG --> IN5
    UI --> IN6
    IN5 --> AG1
    IN6 --> AG1
    AG1 --> EV1
    EV1 --> ENG
    EV1 --> UI
```

## 10. Incremental refactor plan

1. Correct the template return value and the porting guide.
2. Give the sm86 wait a time limit and the sm70 result codes.
3. Fill the driver table in GA10x by wrapping existing functions.
4. Add `query_telemetry` for GA10x and move the HUD to it, then the agent and window code.
5. Have the loader call the table and then start the engine, removing the upward call.
6. Build the engine env block from the table, then drop the duplicate slots.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | UI and loader lose their driver symbols |
| Clarifies ownership | pass | Device Access becomes the only writer |
| Reinforces a boundary | pass | a written contract gains its first callers |
| Avoids spreading legacy | pass | wraps existing code, no fifth interface |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `00-engine/baremetal/drivers/nvidia_ga10x/`, `00-engine/baremetal/drivers/nvidia_gb20x/`, `00-engine/baremetal/ui/tui_hud.inc`, `00-engine/baremetal/os/wm_split.inc`, `00-engine/baremetal/loader.asm`, `00-engine/kernels/sm86/dense/nvrm.asm`
- **Introduce:** a published driver table, a telemetry record, a device fault event
- **Refactor:** move model menu and loading out of the driver
- **Debt consciously accepted:** the three Linux NVIDIA clients stay separate for now, because each needs its own hardware to test
