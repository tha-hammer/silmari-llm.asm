# Bare-Metal Platform Domain

> **Responsibility:** Take a machine from firmware to a running kernel with memory, processors, input and devices, then hand over a model.
> **Confidence:** provisional: two independent platforms do this job, one for CPU inference and one for GPU inference.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| Hand-off record | value object | loader-to-kernel contract, 104 bytes | `02-baremetal-os/uefi_handoff.inc:28` |
| Physical arena | aggregate | one region that only grows | `02-baremetal-os/runtime.asm:57` |
| Machine state | aggregate | global variables of the GPU platform | `00-engine/baremetal/state.inc` |
| Payload record | value object | one loaded model file | `00-engine/baremetal/load/bm_model.inc:15` |
| PCI record | value object | one discovered device | `00-engine/baremetal/discovery.inc:233` |
| Token log | entity | ring of token ids per session | `shared/tlog/tlog.asm:63` |
| Boot test | service | boots images in QEMU | `scripts/test_qemu_boot.py` |

**Implementation locations:** CPU platform in `02-baremetal-os/`; GPU platform in `00-engine/baremetal/loader.asm`, `00-engine/baremetal/runtime.inc`, `00-engine/baremetal/discovery.inc`, `00-engine/baremetal/state.inc`, `00-engine/baremetal/load/`, `00-engine/baremetal/qwen35/`; shared parts in `shared/usb/`, `shared/pci/`, `shared/tlog/`; tested by `scripts/test_qemu_boot.py` and `00-engine/baremetal/tests/boot.py`.

```ebnf
(* 3a: vocabulary *)
Firmware = "Multiboot1" | "UEFI" ;
Platform = "cpu" | "gpu" ;
BootPhase = "loader" | "exit_boot_services" | "kernel" | "engine" ;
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

    subgraph DOMAIN["Bare-Metal Platform (boundary)"]
        AG1["«aggregate» PhysicalArena"]:::aggregate
        AG2["«aggregate» MachineState"]:::gap
        IN1(["«in» IN1 UefiEntry"]):::iface
        IN2(["«in» IN2 EngineLoader"]):::iface
        IN3(["«in» IN3 AllocateMemory"]):::iface
        IN4(["«in» IN4 RunParallel"]):::iface
        OUT1(["«out» OUT1 StartCpuEngine"]):::iface
        OUT2(["«out» OUT2 ProbeGpu"]):::iface
        OUT3(["«out» OUT3 CheckPayload"]):::iface
        OUT4(["«out» OUT4 StoreTokenLog"]):::iface
        EV1[/"«event» EV1 UsbReport"/]:::event
    end

    X1["External: UEFI firmware"]:::external
    X2["External: CPU Inference"]:::external
    X3["External: GPU Device Access"]:::external
    X4["External: Model Artifacts"]:::external
    X5["External: Network Stack"]:::external
    X6["External: Zero-App OS"]:::external

    X1 -->|calls| IN1 --> AG1
    X1 -->|calls| IN2 --> AG2
    X2 -->|calls| IN3 --> AG1
    X2 -->|calls| IN4 --> AG1
    AG1 --> OUT1 -->|"calls"| X2
    AG2 --> OUT2 -->|"calls"| X3
    AG2 --> OUT3 -->|"calls"| X4
    AG1 --> OUT4 -->|"calls"| X5
    AG1 --> EV1 --> X6
    S1[("two xHCI drivers, two loaders")]:::gap
    AG1 -.->|"shared/usb"| S1
    AG2 -.->|"own copy"| S1

    C1{{"C1 · valid hand-off"}}:::contract -.governs.-> IN1
    C2{{"C2 · memory limits"}}:::contract -.governs.-> AG1
    C3{{"C3 · no nesting"}}:::contract -.governs.-> IN4
    C4{{"C4 · loader and engine agree on memory · TARGET"}}:::gap -.governs.-> OUT1
    C5{{"C5 · one writer per field · TARGET"}}:::gap -.governs.-> AG2
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_UefiEntry = "uefi_entry64" , "(" , handoff , ")" , "->" , never returns ;   (* 02-baremetal-os/boot.asm:244 *)
IN2_EngineLoader = "entry" , "(" , imageHandle , "," , systemTable , ")" , "->" , never returns ;   (* 00-engine/baremetal/loader.asm:44 *)
IN3_AllocateMemory = "sys_mmap_anon" , "(" , bytes , ")" , "->" , ( address | error ) ;   (* 02-baremetal-os/runtime.asm:397 *)
IN4_RunParallel = "tp_run" , "(" , function , "," , count , ")" , "->" , completion ;   (* 02-baremetal-os/smp.asm:867 *)
OUT1_StartCpuEngine = "model_init" , "(" , base , "," , size , "," , maxSequence , ")" , "->" , ( "ok" | errorCode ) ;   (* 02-baremetal-os/kernel.asm:416 *)
OUT2_ProbeGpu = "gpu_probe" , "(" , ")" , "->" , nothing ;   (* 00-engine/baremetal/loader.asm:359 *)
OUT3_CheckPayload = "gc_qwen35" , "(" , payloadRecord , ")" , "->" , ( "ok" | "rejected" ) ;   (* 00-engine/baremetal/load/gguf_check.inc:120 *)
OUT4_StoreTokenLog = "tok_store" , "(" , key , "," , tokens , ")" , "->" , ( count | error ) ;   (* shared/net/tokxfer.asm:264 *)

(* 3c: events *)
EV1_UsbReport = "UsbReport" , "{" , device , completionCode , bytes , "}" ;   (* shared/usb/xhci.inc:36, completion callback *)

(* 3d: contracts *)
C1 = governs IN1_UefiEntry
     requires magic == "LLMHAND1"
     ensures a bad magic halts ;
C2 = governs AG1_PhysicalArena
     invariant heapCurrent <= heapEnd
     requires free memory >= 16 MiB ;
C3 = governs IN4_RunParallel
     requires no pool job is running ;
(* TARGET: the loader repeats the engine formula by hand *)
C4 = governs OUT1_StartCpuEngine
     invariant loader memory estimate == engine memory use ;
(* TARGET: state.inc has no owners *)
C5 = governs AG2_MachineState
     invariant each state field has one owning domain ;

(* 3e: aggregates *)
AG1_PhysicalArena = heapBase , heapCurrent , heapEnd ;
AG2_MachineState = Framebuffer , { PciRecord } , GpuState , NetState , UiState , AgentState ;
```

## 4. Aggregates

### AG1 · PhysicalArena
- **Purpose:** give memory to the CPU platform.
- **Root / boundary:** three globals in `02-baremetal-os/runtime.asm`.
- **Invariants enforced** (C2): overflow and end checks; module and kernel ranges are excluded (`02-baremetal-os/runtime.asm:400`).
- **Invariants leaking / unguarded:** memory is never freed.
- **Status:** aggregate.

### AG2 · MachineState
- **Purpose:** everything the GPU platform knows.
- **Root / boundary:** none: a flat list of globals.
- **Invariants enforced** (no contract holds for the root itself): only page-table and PCI limits are checked (`00-engine/baremetal/runtime.inc:161`).
- **Invariants leaking / unguarded:** the console, network, GPU drivers and agent all read or write it.
- **Status:** missing: a shared data bag, not an aggregate.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Model memory estimate | `02-baremetal-os/uefi_loader.asm:1036` | misplaced: copies the engine formula | a value supplied by CPU Inference |
| Chat loop and sessions | `02-baremetal-os/kernel.asm:1268` | misplaced: application logic in the kernel | a console module |
| xHCI drivers | `shared/usb/xhci.asm`, `00-engine/baremetal/drivers/usb_xhci/xhci_kbd.inc` | duplicated function | the shared driver |
| PCI access | `shared/pci/pci.asm:53`, `shared/usb/xhci.asm:152` | duplicated; the README admits it | the shared PCI module |

## 6. Representative flow

CPU platform start from UEFI.

```mermaid
sequenceDiagram
    autonumber
    participant F as UEFI loader
    participant H as Hand-off record
    participant B as boot.asm
    participant K as kernel_main
    participant A as Physical arena
    participant E as CPU engine
    F->>F: load kernel and model
    F->>H: write memory map and model location
    F->>B: jump after ExitBootServices
    B->>K: 64-bit entry
    K->>A: mem_init (persistence)
    K->>K: smp_init and devices
    K->>E: model_init
    E->>K: ready, start chat
```

- **Coupling points:** the GPU loader includes GPU, network, UI and agent sources into one image (`00-engine/baremetal/loader.asm:599`).
- **Hidden dependencies:** `shared/usb/` silently claims one top-level page-table slot (`shared/usb/xhci.asm:1692`); token logging must be set up before the model (`02-baremetal-os/kernel.asm:405`).

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| CPU Inference | direct call and symbol swap | both | clean substitution |
| GPU Device Access | include order and shared globals | both | no module edge |
| Operator Console & Agent | shared globals | both | state file |
| Zero-App OS | linked and copied source | that→this | USB is linked, boot code is copied |

- **Data this domain OWNS:** page tables, interrupt tables, heap, PCI list, input state, token log.
- **Data it only READS (owned elsewhere):** model bytes, firmware memory map, ACPI tables.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| `state.inc` mixes boot, GPU, network, UI and agent state (red AG2, C5) | `00-engine/baremetal/state.inc:92`, `00-engine/baremetal/state.inc:209`, `00-engine/baremetal/state.inc:375` | high | Split by owner, one include per domain |
| The loader memory estimate can drift from the engine (red C4) | `02-baremetal-os/uefi_loader.asm:1036` | med | Share one formula include |
| Two USB drivers and two loaders with separate fixes (red store) | `shared/usb/xhci.asm`, `00-engine/baremetal/drivers/usb_xhci/xhci_kbd.inc`, `00-engine/baremetal/loader.asm` | med | Share the USB driver first |
| No non-execute protection on mapped memory was seen | `00-engine/baremetal/runtime.inc:272` | med | Set it on data ranges |
| Chat and session logic lives in the kernel file | `02-baremetal-os/kernel.asm:1268` | med | Extract a console module |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Split `state.inc` into one include per owner, with no name changes.
2. Mark in each file which domain may write it, and add a text check to CI.
3. Share the memory formula between loader and engine.
4. Move the chat loop out of `kernel.asm`.
5. Trial the shared USB driver in the GPU platform.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | files show who depends on whom |
| Clarifies ownership | pass | each state file has one owner |
| Reinforces a boundary | pass | the CI check keeps the edge |
| Avoids spreading legacy | pass | moves code, copies none |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `00-engine/baremetal/state.inc`, `00-engine/baremetal/loader.asm`, `02-baremetal-os/uefi_loader.asm`, `02-baremetal-os/kernel.asm`
- **Introduce:** per-owner state files and a write check
- **Refactor:** extract the chat loop
- **Debt consciously accepted:** two platforms remain, because one is a multi-core CPU system and the other a single-core GPU host
