#!/usr/bin/env python3
"""Drives test_surgeon_gate: feeds it every gold label, then checks with objdump
that no accepted patch instruction touches memory. Usage: check_surgeon_gate.py <test binary>"""
import json, os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIELDS = ("scenario_id expected_action exc_vec cpl extable bug_warn lock_held irq_ctx side_effect "
          "stack_ok obs_complete rip_sym fault_hex ref_patch_hex contract_hint log_tail").split()

binary = os.path.abspath(sys.argv[1])
gold, accepted = binary + ".gold.tsv", binary + ".accepted.bin"
with open(gold, "w") as out:
    for name in ("pilot_scenarios.jsonl", "scenarios_600.jsonl"):
        with open(os.path.join(ROOT, "dataset", name)) as f:
            for line in f:
                row = json.loads(line)
                out.write("\t".join(str(row[k]) for k in FIELDS) + "\n")
if os.path.exists(accepted):
    os.unlink(accepted)
rc = subprocess.run([binary, gold, accepted]).returncode

dis = subprocess.run(["objdump", "-D", "-z", "-b", "binary", "-m", "i386:x86-64", "-w", accepted],
                     check=True, capture_output=True, text=True).stdout
STACK = re.compile(r"\b(push|pop|enter|leave|call|ret|xlat|movs[bwlq]?\s+%ds|stos|lods|scas|cmps[bwlq]?\s+%es)")
records = os.path.getsize(accepted) // 16
seen, bad = 0, []
for m in re.finditer(r"^\s*([0-9a-f]+):\t([^\t]+)\t(.*)$", dis, re.M):
    if int(m.group(1), 16) % 16:
        continue
    seen += 1
    text = m.group(3)
    unnamed = re.match(r"f2 0f b[cd] *$", m.group(2))  # BSF/BSR with an ignored F2; register form only
    names_only = re.search(r"\b(lea|nop)[wlq]?\b", text)
    if STACK.search(text) or ("(bad)" in text and not unnamed) or (re.search(r"\((?!bad)|(?<!\$)\b0x1{8,}", text) and not names_only):
        bad.append(m.group(2).strip() + "  " + text)
print(f"objdump checked {seen} of {records} accepted encodings, {len(bad)} touch memory or are invalid")
for b in bad[:12]:
    print("  FAIL", b)
sys.exit(1 if rc or bad or seen != records or seen < 5000 else 0)
