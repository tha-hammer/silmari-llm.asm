# Kernel Surgeon Domain

> **Responsibility:** Catch faults in a guest kernel from a hypervisor, ask a local model for an action, and patch, pass on or freeze the guest.
> **Confidence:** firm.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| Surgeon result | value object | pass to Linux, patched or halted | `04-ring1-kernel-surgeon/hv/svm.h:199` |
| Fault hint | value object | seven safety flags and text from the guest | `04-ring1-kernel-surgeon/hv/svm.h:205` |
| Guest state (VMCB) | aggregate | guest processor state | `04-ring1-kernel-surgeon/hv/main.c:7` |
| Last verdict | entity | latest decision, for display | `04-ring1-kernel-surgeon/hv/surgeon.c:16` |
| Scenario | entity | training case with a private expected answer | `04-ring1-kernel-surgeon/dataset/scenarios.py:24` |
| Verify result | value object | reward and safety labels | `04-ring1-kernel-surgeon/verifier/kvm_verifier.py:64` |

**Implementation locations:** `04-ring1-kernel-surgeon/hv/`, `04-ring1-kernel-surgeon/guest/`, `04-ring1-kernel-surgeon/dataset/`, `04-ring1-kernel-surgeon/training/`, `04-ring1-kernel-surgeon/verifier/kvm_verifier.py`, `04-ring1-kernel-surgeon/scripts/pack_r1model.py`.

```ebnf
(* 3a: vocabulary *)
Action = "PASS_TO_LINUX" | "PATCH_BYTES" | "HALT_FOR_DUMP" ;
PatchLength = 1 to 15 bytes ;
Reward = "+1" | "0" | "-1" | "-2" ;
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

    subgraph DOMAIN["Kernel Surgeon (boundary)"]
        AG1["«aggregate» FaultIntervention"]:::aggregate
        AG2["«aggregate» TrainingScenario"]:::aggregate
        IN1(["«in» IN1 HandleFault"]):::iface
        IN2(["«in» IN2 GuestCall"]):::iface
        IN3(["«in» IN3 VerifyOutput"]):::iface
        OUT1(["«out» OUT1 AskModel"]):::iface
        OUT2(["«out» OUT2 WriteGuestCode"]):::iface
        OUT3(["«out» OUT3 ConvertModel"]):::iface
        EV1[/"«event» EV1 FaultIntercepted"/]:::event
        EV2[/"«event» EV2 VerifierRecord"/]:::event
    end

    X1["External: Hypervisor exit loop"]:::external
    X2["External: Guest kernel module"]:::external
    X3["External: Training job"]:::external
    X4["External: Private MiniCPM engine (llm_engine.c)"]:::external
    X5["External: Guest kernel memory"]:::external
    X6["External: llama.cpp tools"]:::external
    X7["External: Hypervisor display"]:::external
    X8["External: Training dashboard"]:::external

    X1 -->|calls| IN1 --> AG1
    X2 -->|calls| IN2 --> AG1
    X3 -->|calls| IN3 --> AG2
    AG1 --> OUT1 -->|"calls"| X4
    AG1 --> OUT2 -->|"calls"| X5
    AG2 --> OUT3 -->|"calls"| X6
    AG1 --> EV1 --> X7
    AG2 --> EV2 --> X8
    S1[("two patch rule sets")]:::gap
    AG1 -.->|"C rules allow memory writes"| S1
    AG2 -.->|"Python rules forbid them"| S1

    C1{{"C1 · fail to halt"}}:::contract -.governs.-> IN1
    C2{{"C2 · safe write range"}}:::contract -.governs.-> OUT2
    C3{{"C3 · kernel mode only"}}:::contract -.governs.-> IN2
    C4{{"C4 · flags are binding · TARGET"}}:::gap -.governs.-> AG1
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_HandleFault = "surgeon_handle_fault" , "(" , guestState , "," , registers , "," , vector , "," , errorCode , "," , faultAddress , ")" , "->" , SurgeonResult ;   (* 04-ring1-kernel-surgeon/hv/surgeon.c:252 *)
IN2_GuestCall = "VMMCALL" , "(" , command , "," , argument , ")" , "->" , ( status | failure ) ;   (* 04-ring1-kernel-surgeon/hv/main.c:61 *)
IN3_VerifyOutput = "verify_one" , "(" , scenario , "," , rawOutput , ")" , "->" , VerifyResult ;   (* 04-ring1-kernel-surgeon/verifier/kvm_verifier.py:305 *)
OUT1_AskModel = "r1_llm_generate" , "(" , prompt , "," , maxTokens , ")" , "->" , text ;   (* 04-ring1-kernel-surgeon/hv/surgeon.c:362 *)
OUT2_WriteGuestCode = "guest_write_gva" , "(" , pageTable , "," , address , "," , bytes , ")" , "->" , ( "ok" | "refused" ) ;   (* 04-ring1-kernel-surgeon/hv/npt.c:131 *)
OUT3_ConvertModel = "llama.cpp converter" , "(" , checkpoint , ")" , "->" , ggufFile ;   (* 04-ring1-kernel-surgeon/scripts/export_gguf.sh:8 *)

(* 3c: events *)
EV1_FaultIntercepted = "FaultIntercepted" , "{" , vector , address , instructionBytes , "}" ;   (* 04-ring1-kernel-surgeon/hv/surgeon.c:343 *)
EV2_VerifierRecord = "VerifierRecord" , "{" , scenario , output , reward , "}" ;   (* 04-ring1-kernel-surgeon/training/grpo_minicpm5.py:60 *)

(* 3d: contracts *)
C1 = governs IN1_HandleFault
     ensures unknown Action becomes "HALT_FOR_DUMP"
     ensures invalid patch becomes "HALT_FOR_DUMP"
     ensures missing model becomes "HALT_FOR_DUMP" ;
C2 = governs OUT2_WriteGuestCode
     requires every page is resolved first
     requires target is not hypervisor memory ;
C3 = governs IN2_GuestCall
     requires guest privilege level == 0 ;
(* TARGET: flags are prompt text only, a missing hint is invented as safe, and memory operands are allowed *)
C4 = governs AG1_FaultIntervention
     requires lock_held == 0 before PATCH_BYTES
     requires irq_ctx == 0 before PATCH_BYTES
     requires FaultHint came from the guest
     ensures patch has no memory operand ;

(* 3e: aggregates *)
AG1_FaultIntervention = GuestState , FaultHint , Action , [ PatchBytes ] , LastVerdict ;
AG2_TrainingScenario = Fault , SafetyFlags , ExpectedAction , VerifyResult ;
```

## 4. Aggregates

### AG1 · FaultIntervention
- **Purpose:** decide and apply one response to one fault.
- **Root / boundary:** `surgeon_handle_fault`.
- **Invariants enforced** (no contract holds for the root itself): patch length equals the faulting instruction, every byte decodes, branches and privileged operations are refused, and anything unclear becomes a halt (`04-ring1-kernel-surgeon/hv/surgeon.c:163`).
- **Invariants leaking / unguarded:** the safety flags are shown to the model but never checked by the code that applies the patch (`04-ring1-kernel-surgeon/hv/surgeon.c:403`).
- **Status:** aggregate with missing invariants.

### AG2 · TrainingScenario
- **Purpose:** teach and score the model.
- **Root / boundary:** the scenario record.
- **Invariants enforced** (no contract holds for the root itself): a patch where none was expected scores -2 (`04-ring1-kernel-surgeon/verifier/kvm_verifier.py:338`).
- **Invariants leaking / unguarded:** its patch rules differ from the runtime rules.
- **Status:** aggregate.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Patch checks | `04-ring1-kernel-surgeon/hv/surgeon.c:163` | correct place, weaker than training | unchanged |
| Patch checks in training | `04-ring1-kernel-surgeon/verifier/kvm_verifier.py:118` | duplicated and different | same rule table |
| Safety-flag policy | `04-ring1-kernel-surgeon/verifier/kvm_verifier.py:337` | misplaced: exists only in training | the hypervisor |
| Prompt text | `04-ring1-kernel-surgeon/hv/surgeon.c:319`, `04-ring1-kernel-surgeon/dataset/scenarios.py:59` | duplicated by hand | one template file |
| Hint layout | `04-ring1-kernel-surgeon/guest/crash_mod/surgeon_crash.c:16`, `04-ring1-kernel-surgeon/hv/svm.h:205` | duplicated layout | one header |

## 6. Representative flow

A bad memory access in the guest.

```mermaid
sequenceDiagram
    autonumber
    participant G as Guest kernel
    participant H as Exit loop
    participant S as surgeon_handle_fault
    participant L as Local model
    participant V as Patch checks
    participant C as Guest code page
    G->>H: hint, then page fault
    H->>S: registers and address
    S->>L: prompt with flags
    L->>S: diagnosis, action, bytes
    S->>V: check bytes
    V->>C: write patch (persistence)
    S->>H: patched
    H->>G: resume
```

- **Coupling points:** the guest and hypervisor share an unversioned hint layout.
- **Hidden dependencies:** the hint is used once by whichever fault comes next (`04-ring1-kernel-surgeon/hv/surgeon.c:295`); fixed physical addresses for model and buffers.

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| Guest Linux kernel | hypercall and trapped faults | both | the guest can influence decisions |
| CPU Inference | none | n/a | has its own engine and file format |
| Zero-App OS | none | n/a | similar model, separate code |

- **Data this domain OWNS:** guest control state, hints, verdicts, scenarios, model format.
- **Data it only READS (owned elsewhere):** model image, guest page tables. It writes guest code pages.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| Safety flags do not limit patching at run time (red contract) | `04-ring1-kernel-surgeon/hv/surgeon.c:403`, `04-ring1-kernel-surgeon/hv/surgeon.c:338` | high | Refuse to patch when a hazard flag is set |
| With no hint, the hypervisor invents a safe one | `04-ring1-kernel-surgeon/hv/surgeon.c:298` | high | Treat a missing hint as unknown, and halt or pass on |
| Run-time checks allow memory-writing patches that training forbids (red store) | `04-ring1-kernel-surgeon/hv/surgeon.c:163`, `04-ring1-kernel-surgeon/verifier/kvm_verifier.py:139` | high | Refuse memory operands in the hypervisor |
| Long prompts are cut without notice, losing the ending | `04-ring1-kernel-surgeon/hv/llm_engine.c:705` | med | Halt when the prompt does not fit |
| Guest access to other model-specific registers is not intercepted | `04-ring1-kernel-surgeon/hv/main.c:94` | med | Intercept sensitive registers |
| This area does not appear in CI | `.github/workflows/ci.yml` | med | Build it and run the patch-check test |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Refuse memory operands in the C checks, matching training.
2. Stop inventing hints: a missing hint may only pass on or halt.
3. Check the hazard flags before applying a patch.
4. Build one list of test patches and run it through both rule sets.
5. Share the hint header between guest and hypervisor.
6. Add the build and test to CI.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | training and run time share test cases |
| Clarifies ownership | pass | the hypervisor owns safety policy |
| Reinforces a boundary | pass | the model answer passes one guarded gate |
| Avoids spreading legacy | pass | no rule is copied again |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `04-ring1-kernel-surgeon/hv/surgeon.c`, `04-ring1-kernel-surgeon/verifier/kvm_verifier.py`, `04-ring1-kernel-surgeon/guest/crash_mod/surgeon_crash.c`
- **Introduce:** a hazard-flag check, shared patch cases, one hint header
- **Refactor:** move safety policy into the hypervisor
- **Debt consciously accepted:** the private engine stays, because hypervisor code cannot link the shared one unchanged
