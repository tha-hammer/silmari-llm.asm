# Mini-GPT Training Domain

> **Responsibility:** Train a small byte-level language model on a CPU, save and resume it, evaluate it and sample from it.
> **Confidence:** firm: it is nearly self-contained.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| Training context (g_trn) | aggregate | shape, memory, optimizer, random state and vocabulary | `03-minigpt-train/train_constants.inc:72` |
| Checkpoint | aggregate | header, vocabulary and weights | `03-minigpt-train/train_constants.inc:29` |
| Training state | value object | optimizer moments and step for exact resume | `03-minigpt-train/train_constants.inc:49` |
| Batch window | value object | T inputs and their next bytes | `03-minigpt-train/main.asm:1264` |
| Completed step | event-like value | the step counter moves after the update | `03-minigpt-train/main.asm:711` |
| Reference trainer | service | PyTorch check of loss and gradients | `scripts/verify_train_ref.py` |

**Implementation locations:** `03-minigpt-train/`; reference checks in `scripts/verify_train_ref.py`, `scripts/verify-train-np/` and `scripts/test_train_checkpoint.py`.

```ebnf
(* 3a: vocabulary *)
Split = "train" | "validation" ;
VocabularySize = 1 to 256 ;
ExitCode = 0 to 10 ;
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

    subgraph DOMAIN["Mini-GPT Training (boundary)"]
        AG1["«aggregate» TrainingRun"]:::aggregate
        AG2["«aggregate» Checkpoint"]:::aggregate
        IN1(["«in» IN1 TrainCommand"]):::iface
        IN2(["«in» IN2 SaveCheckpoint"]):::iface
        IN3(["«in» IN3 LoadCheckpoint"]):::iface
        OUT1(["«out» OUT1 MathKernels"]):::iface
        OUT2(["«out» OUT2 SystemCalls"]):::iface
        EV1[/"«event» EV1 StepCompleted · TARGET"/]:::gap
    end

    X1["External: Researcher (CLI)"]:::external
    X2["External: Training loop"]:::external
    X3["External: CPU Inference"]:::external
    X4["External: Linux kernel"]:::external
    X5["External: Terminal display"]:::external

    X1 -->|calls| IN1 --> AG1
    X2 -->|calls| IN2 --> AG2
    X2 -->|calls| IN3 --> AG2
    AG1 --> OUT1 -->|"links math.o"| X3
    AG2 --> OUT2 -->|"calls"| X4
    AG1 --> EV1 --> X5
    S1[("second thread pool with the same names")]:::gap
    AG1 -.->|"own tp_run"| S1
    X3 -.->|"other tp_run contract"| S1

    C1{{"C1 · usable data"}}:::contract -.governs.-> IN1
    C2{{"C2 · strict load"}}:::contract -.governs.-> IN3
    C3{{"C3 · atomic save"}}:::contract -.governs.-> AG2
    C4{{"C4 · safe shape · TARGET"}}:::gap -.governs.-> AG1
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_TrainCommand = "asm-gpt-train" , "(" , dataFile , "," , options , ")" , "->" , ExitCode ;   (* 03-minigpt-train/main.asm:63 *)
IN2_SaveCheckpoint = "save_checkpoint" , "(" , path , ")" , "->" , ( "0" | "-1" ) ;   (* 03-minigpt-train/main.asm:1624 *)
IN3_LoadCheckpoint = "load_checkpoint" , "(" , path , ")" , "->" , ( "0" | "-1" ) ;   (* 03-minigpt-train/main.asm:1886 *)
OUT1_MathKernels = "shared math" , "(" , vector , ")" , "->" , vector ;   (* Makefile:269 *)
OUT2_SystemCalls = "shared syscalls" , "(" , number , ")" , "->" , status ;   (* Makefile:269 *)

(* 3c: events *)
(* TARGET: the display reads g_trn directly today *)
EV1_StepCompleted = "StepCompleted" , "{" , step , loss , learningRate , "}" ;   (* 03-minigpt-train/main.asm:711 only advances a counter *)

(* 3d: contracts *)
C1 = governs IN1_TrainCommand
     requires each Split length > contextLength
     ensures loss is finite ;
C2 = governs IN3_LoadCheckpoint
     requires magic and version match
     requires fileSize == expected size
     ensures model step == state step ;
C3 = governs AG2_Checkpoint
     invariant file is complete_or_previous ;
(* TARGET: range limits run only for resume and state saving *)
C4 = governs AG1_TrainingRun
     requires batch * contextLength does not overflow ;

(* 3e: aggregates *)
AG1_TrainingRun = ModelShape , Weights , Gradients , OptimizerState , RandomState , Vocabulary ;
AG2_Checkpoint = Header , Vocabulary , Weights , [ TrainingState ] ;
```

## 4. Aggregates

### AG1 · TrainingRun
- **Purpose:** one training process.
- **Root / boundary:** the global `g_trn`.
- **Invariants enforced** (no contract holds for the root itself): a non-finite loss stops before the backward pass (`03-minigpt-train/main.asm:679`); resume needs the same thread count (`03-minigpt-train/main.asm:546`).
- **Invariants leaking / unguarded:** the main, model and display files all reach into the struct.
- **Status:** aggregate with internal leaks.

### AG2 · Checkpoint
- **Purpose:** a restartable saved model.
- **Root / boundary:** the file header.
- **Invariants enforced** (C3): version, size, shape and matching step are checked; saves use a temporary file, sync and rename (`03-minigpt-train/main.asm:1703`).
- **Invariants leaking / unguarded:** weights have no checksum.
- **Status:** aggregate.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Command line, data, loop and checkpoint | `03-minigpt-train/main.asm` | misplaced together: one file of 3,074 lines | separate files |
| Thread pool | `03-minigpt-train/sgemm.asm:60`, `shared/threads.asm` | duplicated: 271 unchanged lines | keep, but rename |
| Optimizer | `03-minigpt-train/model.asm:1383` | correct | unchanged |
| Two Python references | `scripts/verify_train_ref.py`, `scripts/verify-train-np/` | correct: independent on purpose | unchanged |

## 6. Representative flow

A fresh training run.

```mermaid
sequenceDiagram
    autonumber
    participant U as Researcher
    participant M as main.asm
    participant D as Dataset
    participant F as Forward and backward
    participant O as AdamW
    participant C as Checkpoint file
    U->>M: options
    M->>D: map file and build vocabulary
    M->>F: batch window
    F->>M: loss and gradients
    M->>O: update weights
    M->>C: save (persistence)
    M->>U: loss, samples
```

- **Coupling points:** the display and model code read `g_trn` directly.
- **Hidden dependencies:** vocabulary tables must stay adjacent, because they are written as one block (`03-minigpt-train/main.asm:1821`).

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| CPU Inference | linked math object | this→that | small and stable |
| Model Artifacts | none | n/a | its checkpoint format is private |

- **Data this domain OWNS:** weights, gradients, optimizer state, checkpoint format.
- **Data it only READS (owned elsewhere):** the text corpus.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| No training test runs in CI | `.github/workflows/ci.yml`, `scripts/test_train_checkpoint.py` | high | Add the existing fast tests to CI |
| Size limits are skipped in plain runs (red contract) | `03-minigpt-train/main.asm:493`, `03-minigpt-train/model.asm:104` | med | Run the same limit check every time |
| `tp_run` has a different signature here (red store) | `03-minigpt-train/sgemm.asm:255`, `shared/threads.asm:521` | low | Rename the local one |
| The display reads the training struct (red event) | `03-minigpt-train/tui.asm:35` | low | Pass it a small step record |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Run the training tests in CI.
2. Apply the shape limits in every mode.
3. Rename the local pool functions.
4. Split checkpoint code from `main.asm` into its own file.
5. Pass a step record to the display.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | display and pool are decoupled |
| Clarifies ownership | pass | checkpoint code has one file |
| Reinforces a boundary | pass | the step record marks an edge |
| Avoids spreading legacy | pass | no shared global is added |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `03-minigpt-train/main.asm`, `03-minigpt-train/tui.asm`, `03-minigpt-train/sgemm.asm`, `.github/workflows/ci.yml`
- **Introduce:** a step record
- **Refactor:** split `main.asm`
- **Debt consciously accepted:** the separate thread pool stays, because its job shape differs
