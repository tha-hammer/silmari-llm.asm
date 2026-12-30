# GPU ISA Toolchain Domain

> **Responsibility:** Decode, encode, audit and trace GPU machine code, and search for faster instruction schedules.
> **Confidence:** provisional: `07-spec-sass/` is a CUDA-based experiment that shares the subject but almost no code with the toolchain.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| Instruction | value object | decoded 128-bit word | `00-engine/tools/sass-toolchain/codec.py:57` |
| Control | value object | stall count, barriers and reuse flags | `00-engine/tools/sass-toolchain/codec.py:9` |
| Form | value object | definition of one encoding | `00-engine/tools/sass-toolchain/isa.py:94` |
| Finding | value object | audit error, warning or note | `00-engine/tools/sass-toolchain/hazards.py:9` |
| Image | entity | kernel bytes taken from an object file | `00-engine/tools/sass-toolchain/images.py:10` |
| Schedule state | value object | one legal order with stall counts | `07-spec-sass/spec_sass/sass_mutator.py:122` |
| Judge result | value object | difference from the original kernel | `07-spec-sass/spec_sass/runtime_bridge.py:45` |

**Implementation locations:** `00-engine/tools/sass-toolchain/*.py`, `00-engine/tools/qmd/gen_qmd_v5_table.py`, `00-engine/tools/trace/`, `07-spec-sass/spec_sass/*.py`, `07-spec-sass/demo_spec_sass.py`.

```ebnf
(* 3a: vocabulary *)
Arch = "SM37" | "SM50" | "SM70" | "SM86" | "SM89" ;
Severity = "error" | "warning" | "note" ;
SlotState = "valid" | "banned" ;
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

    subgraph DOMAIN["GPU ISA Toolchain (boundary)"]
        AG1["«aggregate» IsaTable"]:::aggregate
        AG2["«aggregate» MutantPool"]:::aggregate
        IN1(["«in» IN1 VerifyKernels"]):::iface
        IN2(["«in» IN2 AuditHazards"]):::iface
        IN3(["«in» IN3 CompareTrace"]):::iface
        IN4(["«in» IN4 OptimizeSchedule"]):::iface
        OUT1(["«out» OUT1 ReadKernelObjects"]):::iface
        OUT2(["«out» OUT2 FakeDevice"]):::iface
        OUT3(["«out» OUT3 CudaRuntime"]):::iface
        EV1[/"«event» EV1 ChampionFound"/]:::event
    end

    X1["External: Build and CI"]:::external
    X2["External: Kernel author"]:::external
    X3["External: GPU Inference Engines"]:::external
    X4["External: GPU Device Access"]:::external
    X5["External: NVIDIA CUDA toolkit"]:::external
    X6["External: Live decoder thread"]:::external

    X1 -->|calls| IN1 --> AG1
    X1 -->|calls| IN2 --> AG1
    X1 -->|calls| IN3 --> AG1
    X2 -->|calls| IN4 --> AG2
    AG1 --> OUT1 -->|"symbol names"| X3
    AG1 --> OUT2 -->|"replaces device symbols at link"| X4
    AG2 --> OUT3 -->|"calls"| X5
    AG2 --> EV1 --> X6
    S1[("separate hazard checkers")]:::gap
    X3 -.->|"audit_sass.py copies"| S1
    AG1 -.->|"hazards.py"| S1

    C1{{"C1 · no empty pass"}}:::contract -.governs.-> IN1
    C2{{"C2 · unambiguous forms"}}:::contract -.governs.-> AG1
    C3{{"C3 · safe swap"}}:::contract -.governs.-> AG2
    C4{{"C4 · champion payload"}}:::contract -.governs.-> EV1
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_VerifyKernels = "sass.py verify" , "(" , arch , "," , objectFiles , ")" , "->" , ( "0 clean" | "1 errors" | "2 nothing audited" ) ;   (* 00-engine/tools/sass-toolchain/sass.py:106 *)
IN2_AuditHazards = "audit" , "(" , image , "," , arch , ")" , "->" , { Finding } ;   (* 00-engine/tools/sass-toolchain/hazards.py:133 *)
IN3_CompareTrace = "cmp.py" , "(" , baseline , "," , candidate , ")" , "->" , ( "same" | "different" ) ;   (* 00-engine/tools/trace/cmp.py *)
IN4_OptimizeSchedule = "optimize" , "(" , kernel , "," , budget , ")" , "->" , championKernel ;   (* 07-spec-sass/spec_sass/potts_surrogate.py:296 *)
OUT1_ReadKernelObjects = "sass_kernels_start and sass_kernels_end" , "(" , ")" , "->" , Image ;   (* 00-engine/tools/sass-toolchain/images.py:31 *)
OUT2_FakeDevice = "trace_nvrm" , "(" , launch , ")" , "->" , traceRecord ;   (* 00-engine/tools/trace/trace_nvrm.asm *)
OUT3_CudaRuntime = "cuDriver" , "(" , module , ")" , "->" , status ;   (* 07-spec-sass/csrc/spec_sass_runtime.cu:87 *)

(* 3c: events *)
EV1_ChampionFound = "ChampionFound" , "{" , kernelBytes , schedule , speed , "}" ;   (* 07-spec-sass/demo_spec_sass.py:222, in-process queue *)

(* 3d: contracts *)
C1 = governs IN1_VerifyKernels
     ensures exit == 2 when no kernel was audited
     ensures exit == 1 when any Finding is error ;
C2 = governs AG1_IsaTable
     invariant base and mask do not overlap
     ensures unknown encoding is an error ;
C3 = governs AG2_MutantPool
     requires MutantSlot is valid
     ensures divergence bans the slot and restores the golden kernel ;
C4 = governs EV1_ChampionFound
     schema { kernelBytes , schedule , speed } ;

(* 3e: aggregates *)
AG1_IsaTable = Arch , { Form } ;
AG2_MutantPool = GoldenKernel , { MutantSlot } , { Checkpoint } ;
```

## 4. Aggregates

### AG1 · IsaTable
- **Purpose:** the known encodings of one instruction set.
- **Root / boundary:** `isa.py` tables.
- **Invariants enforced** (C2): opcode bits must not overlap their mask, and unknown encodings raise an error (`00-engine/tools/sass-toolchain/isa.py:112`).
- **Invariants leaking / unguarded:** the NASM macros that build production kernels are a second, separate encoding (`00-engine/kernels/sm86/dense/sass_sm86.inc`).
- **Status:** aggregate. The double encoding is useful as a cross-check.

### AG2 · MutantPool
- **Purpose:** kernel variants tried during live decoding.
- **Root / boundary:** the engine in `07-spec-sass/csrc/spec_sass_runtime.cu:87`.
- **Invariants enforced** (C3): swaps refuse invalid or banned slots; banning the active slot returns to the original.
- **Invariants leaking / unguarded:** the original slot itself can be banned (`07-spec-sass/csrc/spec_sass_runtime.cu:524`).
- **Status:** aggregate, experimental.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Main hazard audit | `00-engine/tools/sass-toolchain/hazards.py:133` | correct | unchanged |
| Other hazard audits | `00-engine/kernels/sm86/dense/audit_sass.py`, `00-engine/kernels/sm70/dense/audit_sass_sm70.py` | duplicated: separate rules | the toolchain |
| SASS emulators | `00-engine/tools/sass-toolchain/sm86_emu.py`, `00-engine/kernels/sm86/qwen35-moe/tests/sass_emu.py` | duplicated: two independent emulators | one emulator |
| Latency model in the optimizer | `07-spec-sass/spec_sass/sass_mutator.py:150` | duplicated: second latency table | import from the toolchain |

## 6. Representative flow

Verify the kernels in a built engine.

```mermaid
sequenceDiagram
    autonumber
    participant B as make verify-sass
    participant S as sass.py
    participant I as images.py
    participant C as codec.py
    participant H as hazards.py
    participant R as Report
    B->>S: object files and architecture
    S->>I: find kernel bytes
    I->>C: decode words
    C->>H: instruction list
    H->>R: write findings (persistence is console output only)
    S->>B: exit code
```

- **Coupling points:** kernel symbol names are hard-coded in `00-engine/tools/sass-toolchain/images.py:31`.
- **Hidden dependencies:** the optimizer has developer-specific paths (`07-spec-sass/spec_sass/sass_mutator.py:30`).

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| GPU Inference Engines | reads object files | this→that | one-way, healthy |
| GPU Device Access | link-time replacement | this→that | trace shim |
| CUDA toolkit | library | this→that | only `07-spec-sass/` |

- **Data this domain OWNS:** encoding tables, generated descriptor table, trace baselines, mutant slots.
- **Data it only READS (owned elsewhere):** kernel objects, NASM macros, model files.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| Hazard rules live in several places and can disagree (red store) | `00-engine/tools/sass-toolchain/hazards.py:133`, `00-engine/kernels/sm86/dense/audit_sass.py`, `00-engine/kernels/sm70/dense/audit_sass_sm70.py` | high | Share one rule table |
| The Blackwell target passes an architecture that the verifier does not list | `00-engine/targets/nvidia-gb20x.mk:14`, `00-engine/tools/sass-toolchain/sass.py:20` (read from code, not run) | med | Route it to `00-engine/kernels/sm86/dense/check_sm120.py` |
| The optimizer codec check passes when the toolchain is missing | `07-spec-sass/spec_sass/sass_mutator.py:93` | med | Fail when it cannot check |
| A swapped kernel is compared only about once per 64 steps | `07-spec-sass/spec_sass/qwen3_q4k.py:836` | med | Judge the first steps after every swap |
| A repository check script builds directories that no longer exist | `00-engine/tools/sass-toolchain/verify_repo.sh:18` | low | Update the paths |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Fix the outdated paths and the missing-toolchain pass.
2. Send the Blackwell target to its own checker.
3. Move latency and barrier rules into one data file.
4. Make the two older audit scripts read that file, then compare results and retire them.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | checkers depend on one table |
| Clarifies ownership | pass | the toolchain owns hazard rules |
| Reinforces a boundary | pass | kernel packs call the tool, not a copy |
| Avoids spreading legacy | pass | no further checker is added |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `00-engine/tools/sass-toolchain/hazards.py`, `00-engine/tools/sass-toolchain/sass.py`, `07-spec-sass/spec_sass/sass_mutator.py`, `00-engine/Makefile`
- **Introduce:** one hazard rule table
- **Refactor:** retire duplicate audits
- **Debt consciously accepted:** `07-spec-sass/` keeps its CUDA dependency because it is an experiment
