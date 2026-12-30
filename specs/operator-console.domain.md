# Operator Console & Agent Domain

> **Responsibility:** Give a local operator a split-screen chat, and let the model change the running system through tools.
> **Confidence:** provisional: the user interface and the agent could be two domains, but they share one loop and one set of globals.
> **Owns the motivating feature/change:** no

Notation: blue = interface on the boundary, orange = aggregate, yellow = event, dashed green = contract, red = drift (explained in §8). `(* TARGET *)` marks something that does not exist today.

## 1. Ubiquitous language

| Term | Kind | Meaning | Source (path) |
|---|---|---|---|
| Agent turn | aggregate | prefill, decode and tool loop for one message | `00-engine/baremetal/os/agent_harness.inc:1720` |
| Tool call | value object | parsed tool name and arguments | `00-engine/baremetal/os/agent_harness.inc:310` |
| App slot | aggregate | one in-memory app: source, bytecode, data | `00-engine/baremetal/os/app_fs.inc:10` |
| Tiny-C machine | entity | bytecode runner with bounds checks | `00-engine/baremetal/os/tiny_c.inc:20` |
| Right-pane mode | value object | status, app list or running app | `00-engine/baremetal/os/wm_split.inc:29` |
| Remote tool permission | value object | operator opt-in for network requests | `00-engine/baremetal/state.inc:403` |
| Compiler test | service | runs the Tiny-C compiler off target | `00-engine/baremetal/tests/test_tiny_c.py` |

**Implementation locations:** `00-engine/baremetal/os/`, `00-engine/baremetal/ui/tui_hud.inc`, `00-engine/baremetal/console.inc`, `00-engine/baremetal/mouse.inc`; tested by `00-engine/baremetal/tests/test_tiny_c.py`.

```ebnf
(* 3a: vocabulary *)
Tool = "inspect_os" | "set_theme" | "app_list" | "app_read" | "app_write" | "app_run" | "read_web_ui" | "patch_web_ui" ;
PaneMode = "HUD" | "APPS" | "APP" ;
Origin = "local" | "remote" ;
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

    subgraph DOMAIN["Operator Console & Agent (boundary)"]
        AG1["«aggregate» AgentSession"]:::aggregate
        AG2["«aggregate» AppSlot"]:::aggregate
        IN1(["«in» IN1 RunConsole"]):::iface
        IN2(["«in» IN2 LocalTurn"]):::iface
        IN3(["«in» IN3 RemoteTurn"]):::iface
        IN4(["«in» IN4 WriteApp"]):::iface
        OUT1(["«out» OUT1 ModelOps"]):::iface
        OUT2(["«out» OUT2 FormatTurn"]):::iface
        OUT3(["«out» OUT3 ReadGpuState"]):::gap
        OUT4(["«out» OUT4 RegisterEngine"]):::iface
        EV1[/"«event» EV1 AppCallback"/]:::event
    end

    X1["External: GPU Device Access"]:::external
    X2["External: Local operator"]:::external
    X3["External: Inference Serving"]:::external
    X4["External: GPU Inference Engines"]:::external
    X5["External: Tokenization & Prompting"]:::external
    X6["External: Running app"]:::external

    X1 -->|calls| IN1 --> AG1
    X2 -->|calls| IN2 --> AG1
    X3 -->|calls| IN3 --> AG1
    X2 -->|calls| IN4 --> AG2
    AG1 --> OUT1 -->|"function table"| X4
    AG1 --> OUT2 -->|"calls"| X5
    AG1 --> OUT3 -.->|"driver symbols"| X1
    AG1 --> OUT4 -->|"calls"| X3
    AG2 --> EV1 --> X6
    S1[("state.inc globals")]:::gap
    AG1 -.->|"agent flags"| S1
    X3 -.->|"reads permission flags"| S1
    X1 -.->|"sets tui_active"| S1

    C1{{"C1 · staged compile"}}:::contract -.governs.-> IN4
    C2{{"C2 · bounded program"}}:::contract -.governs.-> AG2
    C3{{"C3 · bounded loop"}}:::contract -.governs.-> AG1
    C4{{"C4 · permission at the tool · TARGET"}}:::gap -.governs.-> IN3
```

## 3. Grammar

```ebnf
(* 3b: interfaces *)
IN1_RunConsole = "os_main_run" , "(" , ")" , "->" , until reboot or shutdown ;   (* 00-engine/baremetal/os/agent_harness.inc:2559 *)
IN2_LocalTurn = "agent_run_tui_turn" , "(" , prompt , "," , maxTokens , "," , toolsEnabled , ")" , "->" , replyShown ;   (* 00-engine/baremetal/os/agent_harness.inc:2237 *)
IN3_RemoteTurn = "agent_http_generate" , "(" , request , "," , stats , ")" , "->" , "done" ;   (* 00-engine/baremetal/os/agent_harness.inc:2421 *)
IN4_WriteApp = "app_fs_write" , "(" , name , "," , code , "," , language , "," , open , ")" , "->" , ( slot | "-1" ) ;   (* 00-engine/baremetal/os/app_fs.inc:184 *)
OUT1_ModelOps = "llm_hal_prefill and llm_hal_decode_step" , "(" , tokens , ")" , "->" , nextToken ;   (* 00-engine/baremetal/hal/llm_ops.inc:66 *)
OUT2_FormatTurn = "chat_fam_emit_turn" , "(" , family , "," , role , "," , text , ")" , "->" , count ;   (* 00-engine/baremetal/os/chat_families.inc:265 *)
OUT3_ReadGpuState = "m2_rm_control and m2_vram_cur" , "(" , parameters , ")" , "->" , temperature and memory use ;   (* 00-engine/baremetal/ui/tui_hud.inc:824 *)
OUT4_RegisterEngine = "http_register_engine" , "(" , callback , ")" , "->" , nothing ;   (* 00-engine/baremetal/os/agent_harness.inc:2585 *)

(* 3c: events *)
EV1_AppCallback = "AppCallback" , "{" , kind , key , tick , mouse , "}" ;   (* 00-engine/baremetal/os/wm_split.inc:2052 *)

(* 3d: contracts *)
C1 = governs IN4_WriteApp
     requires source size < 16384
     ensures failed compile keeps previous Bytecode ;
C2 = governs AG2_AppSlot
     invariant steps per callback <= 500000
     invariant memory access is in_bounds
     invariant call depth <= 64 ;
C3 = governs AG1_AgentSession
     invariant tool steps per turn <= 10
     ensures "/reset" clears remote permission ;
(* TARGET: the check is made earlier, in the HTTP file *)
C4 = governs IN3_RemoteTurn
     requires Origin and permission are checked where the Tool runs ;

(* 3e: aggregates *)
AG1_AgentSession = { AgentTurn } , ToolPermission , Sampling ;
AG2_AppSlot = Name , Source , Bytecode , Data , FaultState ;
```

## 4. Aggregates

### AG1 · AgentSession
- **Purpose:** one conversation that may call tools.
- **Root / boundary:** the `ag_*` globals.
- **Invariants enforced** (C3): at most 10 tool steps per turn (`00-engine/baremetal/os/agent_harness.inc:13`); remote permission starts off and is cleared by `/reset`.
- **Invariants leaking / unguarded:** `agent_exec_tool` does not check permission itself; its one caller must (`00-engine/baremetal/os/agent_harness.inc:774`). A remote request clears the local conversation cache.
- **Status:** anemic: rules are split between the loop and the HTTP file.

### AG2 · AppSlot
- **Purpose:** one small program written by the operator or the model.
- **Root / boundary:** the app table.
- **Invariants enforced** (C2): 16 slots, source under 16 KiB, a failed compile keeps the old program, 500,000 steps per callback (`00-engine/baremetal/os/app_fs.inc:216`, `00-engine/baremetal/os/tiny_c.inc:24`).
- **Invariants leaking / unguarded:** saving an app also redraws windows.
- **Status:** aggregate: well guarded.

## 5. Logic placement

| Logic | Current location (path) | Verdict | Target location |
|---|---|---|---|
| Tool execution | `00-engine/baremetal/os/agent_harness.inc:774` | correct place, no permission check inside | add the check here |
| JSON string helpers | `00-engine/baremetal/net/http_openai.inc:78` | misplaced: the agent depends on the HTTP file | a small shared text module |
| Slash commands | `00-engine/baremetal/os/agent_harness.inc:2653`, `00-engine/baremetal/console.inc:1306` | duplicated: overlapping commands in two shells | one command table |
| Tiny-C machine | `00-engine/baremetal/os/tiny_c.inc:5070` | correct | unchanged |

## 6. Representative flow

The operator asks for a change to an app.

```mermaid
sequenceDiagram
    autonumber
    participant O as Operator
    participant A as Agent loop
    participant L as Model table
    participant X as agent_exec_tool
    participant F as App table
    participant W as Right pane
    O->>A: chat line
    A->>L: prefill and decode
    L->>A: text with tool call
    A->>X: app_write
    X->>F: compile, then store (persistence in memory)
    F->>W: redraw
    X->>A: tool result
    A->>L: next step
    A->>O: reply
```

- **Coupling points:** the HUD calls the GPU driver, and app storage calls window drawing.
- **Hidden dependencies:** this layer is built only with `QWEN35_ENGINE`; globals in `00-engine/baremetal/state.inc:380`.

## 7. Integration & ownership

| Talks to | Mechanism | Direction | Notes |
|---|---|---|---|
| GPU Inference Engines | function table | this→that | a good boundary |
| GPU Device Access | shared globals | this→that | violation |
| Inference Serving | callback and shared flags | both | permission split across files |
| Network Stack | direct call | this→that | polling |

- **Data this domain OWNS:** themes, apps, chat log, permission flags, web preview. All are in memory only.
- **Data it only READS (owned elsewhere):** model information, GPU state, network address.

## 8. Gaps & risks

| Gap | Evidence (path) | Severity | Target remedy |
|---|---|---|---|
| Tool permission relies on callers (red contract) | `00-engine/baremetal/os/agent_harness.inc:774`, `00-engine/baremetal/net/http_openai.inc:3216` | med | Check permission at the start of tool execution |
| With remote tools on, every token holder can change apps and the preview | `SECURITY.md:26` | med | Allow a read-only subset for remote use |
| The console reads and calls driver internals (red outbound port) | `00-engine/baremetal/ui/tui_hud.inc:824`, `00-engine/baremetal/os/agent_harness.inc:982` | high | Use the telemetry call in GPU Device Access |
| A remote chat clears the local conversation cache | `00-engine/baremetal/os/agent_harness.inc:2438` | med | Save and restore, or warn the operator |
| Agent, UI, network and GPU state share one global file (red store) | `00-engine/baremetal/state.inc:380` | med | Move agent state into its own include |
| An unknown slash command is sent to the model | `00-engine/baremetal/os/agent_harness.inc:3127` | low | Show an error |

## 9. Target design

N/A. No feature was named for this run, and this domain does not own the candidate change (see [gpu-device-access](./gpu-device-access.domain.md) §9). Its own improvements are in §10.

## 10. Incremental refactor plan

1. Report unknown slash commands.
2. Pass request origin into tool execution and check permission there.
3. Move agent and app state from `state.inc` into an owned include file.
4. Replace driver reads with the telemetry call when Device Access offers it.
5. Put slash commands in one table used by both shells.

## 11. Transition validation

| Principle | Result | Justification |
|---|---|---|
| Reduces coupling | pass | driver and HTTP details leave the console |
| Clarifies ownership | pass | the agent owns permission |
| Reinforces a boundary | pass | the tool entry becomes a guarded port |
| Avoids spreading legacy | pass | globals shrink, none are added |

These verdicts judge the plan in §10, not the current code.

## 12. Required changes

- **Modify:** `00-engine/baremetal/os/agent_harness.inc`, `00-engine/baremetal/ui/tui_hud.inc`, `00-engine/baremetal/os/wm_split.inc`, `00-engine/baremetal/state.inc`
- **Introduce:** a command table and an owned agent-state file
- **Refactor:** move JSON helpers out of the HTTP file
- **Debt consciously accepted:** apps stay in memory only; saving them needs a storage domain
