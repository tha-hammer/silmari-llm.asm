# Zero-App OS Domain

> **Responsibility:** Boot a kernel whose local model writes small programs, then assemble, isolate, run and repair them.
> **Confidence:** firm.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| App source | entity | program text written by the model | `06-zero-app-os/src/zapp_ai.asm:87` |
| Sandbox | aggregate | user-mode mappings and control state | `06-zero-app-os/src/sandbox.asm:55` |
| Sandbox result | value object | exit reason, fault address and registers | `06-zero-app-os/src/constants.inc:148` |
| Run outcome | value object | ok, abort, assembly error, fault, timeout or visual error | `06-zero-app-os/src/zapp_ai.asm:63` |
| Patch block | value object | replacement for a range of lines | `06-zero-app-os/src/zapp_ai.asm:43` |
| Frame contract | value object | registers given to an app for each frame | `06-zero-app-os/src/sandbox.asm:338` |
| Validator pool | service | scores programs in QEMU | `06-zero-app-os/scripts/qemu_validator.py` |

**Implementation locations:** `06-zero-app-os/src/`, `06-zero-app-os/apps/`, `06-zero-app-os/apps160/`, `06-zero-app-os/train/`; validated by `06-zero-app-os/scripts/qemu_validator.py`.

```ebnf
(* 3a: vocabulary *)
RunOutcome = "OK" | "ABORT" | "ASM_ERR" | "FAULT" | "TIMEOUT" | "VISUAL_ERR" ;
FrameReturn = "0 present" | "1 finished" ;
AttemptCount = 1 to 6 ;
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

    subgraph DOMAIN["Zero-App OS (boundary)"]
        AG1["«aggregate» Sandbox"]:::aggregate
        AG2["«aggregate» RepairCycle"]:::aggregate
        IN1(["«in» IN1 BuildApp"]):::iface
        IN2(["«in» IN2 Assemble"]):::iface
        IN3(["«in» IN3 RunFrame"]):::iface
        IN4(["«in» IN4 EvaluateTape"]):::iface
        OUT1(["«out» OUT1 UsbInput"]):::iface
        OUT2(["«out» OUT2 LocalModel"]):::iface
        EV1[/"«event» EV1 AppFault"/]:::event
        EV2[/"«event» EV2 TimerTick"/]:::event
    end

    X1["External: Operator (shell)"]:::external
    X2["External: Training scripts"]:::external
    X3["External: Bare-Metal Platform"]:::external
    X4["External: Private MiniCPM engine (zapp_llm.asm)"]:::external
    X5["External: Repair prompt builder"]:::external
    X6["External: Sandbox watchdog"]:::external

    X1 -->|calls| IN1 --> AG2
    X1 -->|calls| IN2 --> AG2
    X1 -->|calls| IN3 --> AG1
    X2 -->|calls| IN4 --> AG1
    AG1 --> OUT1 -->|"calls"| X3
    AG2 --> OUT2 -->|"calls"| X4
    AG1 --> EV1 --> X5
    AG1 --> EV2 --> X6
    S1[("two frame loops")]:::gap
    IN4 -.->|"frame160.asm rule"| S1
    IN1 -.->|"zapp_ai.asm rule"| S1

    C1{{"C1 · known instructions only"}}:::contract -.governs.-> IN2
    C2{{"C2 · isolation"}}:::contract -.governs.-> AG1
    C3{{"C3 · fault record"}}:::contract -.governs.-> EV1
    C4{{"C4 · one return rule · TARGET"}}:::gap -.governs.-> IN3
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_BuildApp = "run_ai_pipeline" , "(" , task , "," , brokenSource , "," , maxFrames , "," , maxRepairs , ")" , "->" , ( "1" | "0" ) ;   (* 06-zero-app-os/src/zapp_ai.asm:3549 *)
IN2_Assemble = "uasm_assemble" , "(" , source , "," , length , "," , output , "," , maxBytes , ")" , "->" , ( byteCount | "-1" ) ;   (* 06-zero-app-os/src/uasm.asm:46 *)
IN3_RunFrame = "sandbox_run_frame160" , "(" , ticks , "," , input , "," , timeout , ")" , "->" , SandboxResult ;   (* 06-zero-app-os/src/sandbox.asm:345 *)
IN4_EvaluateTape = "eval160" , "(" , frames , "," , blit , "," , inputTape , "," , source , ")" , "->" , score ;   (* 06-zero-app-os/src/frame160.asm:336 *)
OUT1_UsbInput = "usb2ps2_poll" , "(" , ")" , "->" , keys and mouse ;   (* 06-zero-app-os/src/drivers.asm:1351 *)
OUT2_LocalModel = "zapp_llm_generate_raw" , "(" , prompt , "," , callbacks , ")" , "->" , ( length | "-2 cancelled" ) ;   (* 06-zero-app-os/src/zapp_llm.asm:4987 *)

(* 3c: events *)
EV1_AppFault = "AppFault" , "{" , vector , address , instruction , registers , "}" ;   (* 06-zero-app-os/src/sandbox.asm:432 *)
EV2_TimerTick = "TimerTick" , "{" , ticks , abortKey , "}" ;   (* 06-zero-app-os/src/sandbox.asm:568, 1000 Hz *)

(* 3d: contracts *)
C1 = governs IN2_Assemble
     requires mnemonic in fixed table
     ensures byteCount <= maxBytes
     ensures labels are unique ;
C2 = governs AG1_Sandbox
     invariant code pages are not writable
     invariant data pages are not executable
     ensures control returns within the time limit ;
C3 = governs EV1_AppFault
     schema SandboxResult ;
(* TARGET: frame160.asm rejects other values, zapp_ai.asm accepts them *)
C4 = governs IN3_RunFrame
     requires FrameReturn in ( 0 , 1 ) ;

(* 3e: aggregates *)
AG1_Sandbox = CodePage , DataPages , StackPages , GuardPages , SandboxResult ;
AG2_RepairCycle = AppSource , { Attempt } , RunOutcome , { PatchBlock } ;
```

## 4. Aggregates

### AG1 · Sandbox
- **Purpose:** run untrusted code without harming the kernel.
- **Root / boundary:** the sandbox control block.
- **Invariants enforced** (C2): code is not writable, data is not executable, kernel pages are supervisor-only, and a 150 ms limit applies per frame (`06-zero-app-os/src/sandbox.asm:65`).
- **Invariants leaking / unguarded:** only the first 64 KiB of data is cleared between runs (`06-zero-app-os/src/sandbox.asm:252`).
- **Status:** aggregate: the strongest boundary in the repository.

### AG2 · RepairCycle
- **Purpose:** write, test and fix one app.
- **Root / boundary:** `run_ai_pipeline`.
- **Invariants enforced** (no contract holds for the root itself): bounded number of repair attempts (`06-zero-app-os/src/zapp_ai.asm:3765`).
- **Invariants leaking / unguarded:** screen drawing is mixed into the loop.
- **Status:** aggregate, mixed with display code.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Isolation | `06-zero-app-os/src/sandbox.asm:55` | correct | unchanged |
| Frame loop | `06-zero-app-os/src/frame160.asm:151`, `06-zero-app-os/src/zapp_ai.asm:3058` | duplicated and different | one loop |
| Boot code | `06-zero-app-os/src/boot.asm`, `02-baremetal-os/boot.asm` | duplicated: 178 unchanged lines | Bare-Metal Platform |
| Patch parsing | `06-zero-app-os/src/zapp_ai.asm`, `06-zero-app-os/scripts/v2_patch_lib.py:136` | duplicated in two languages | keep, with shared test cases |

## 6. Representative flow

Create an app and repair it after a fault.

```mermaid
sequenceDiagram
    autonumber
    participant U as Operator
    participant P as run_ai_pipeline
    participant L as Local model
    participant A as uasm_assemble
    participant S as Sandbox
    participant B as Source buffer
    U->>P: task
    P->>L: generation prompt
    L->>B: source text (persistence in memory)
    P->>A: assemble
    A->>S: machine code
    S->>P: fault record
    P->>L: repair prompt
    L->>B: patch blocks
    P->>U: running app
```

- **Coupling points:** the repair loop also draws the interface (`06-zero-app-os/src/zapp_ai.asm:3929`).
- **Hidden dependencies:** the sandbox must start after the display (`06-zero-app-os/src/kernel.asm:122`); page-table slots are divided by convention with `shared/usb/`.

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| Bare-Metal Platform | linked USB, copied boot code | this→that | about a third of the driver lines overlap |
| CPU Inference | none | n/a | has its own engine and format |

- **Data this domain OWNS:** app source, sandbox pages, its model state.
- **Data it only READS (owned elsewhere):** the packed model file.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| Two frame loops accept different return values (red store, contract) | `06-zero-app-os/src/frame160.asm:237`, `06-zero-app-os/src/zapp_ai.asm:3194` | med | Use one loop for shell and training scores |
| Extra processor protections for user pages (SMEP, SMAP) are not enabled | `06-zero-app-os/src/boot.asm:189` | med | Enable them when the processor offers them |
| CI runs only the build and a smoke test | `.github/workflows/ci.yml:508`, `06-zero-app-os/scripts/verify_qemu.py` | med | Add the QEMU validator tests |
| App data beyond 64 KiB survives between apps | `06-zero-app-os/src/sandbox.asm:252` | low | Clear the whole range |
| Boot and driver code is copied | `06-zero-app-os/src/drivers.asm`, `02-baremetal-os/drivers.asm` | low | Share the boot trampoline first |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Clear all app data between runs.
2. Pick the strict return rule and use it in both loops.
3. Merge the two loops behind one function.
4. Add the validator tests to CI.
5. Enable the extra processor protections with a feature check.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | display leaves the repair loop |
| Clarifies ownership | pass | one loop owns the frame rule |
| Reinforces a boundary | pass | the sandbox edge is stricter |
| Avoids spreading legacy | pass | copied loop is removed |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `06-zero-app-os/src/sandbox.asm`, `06-zero-app-os/src/frame160.asm`, `06-zero-app-os/src/zapp_ai.asm`, `.github/workflows/ci.yml`
- **Introduce:** one shared frame loop
- **Refactor:** separate drawing from repair
- **Debt consciously accepted:** its private engine stays, because it runs a different model and file format
