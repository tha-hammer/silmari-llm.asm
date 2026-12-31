/*
 * Host test of the patch safety gate. Runs the real exit loop, fault handler, patch
 * checks and model engine; only hardware (VMRUN, MSRs, guest RAM, display) is faked.
 * The toy model has no layers and always answers with vocabulary entry 0.
 * Build & run: make test-surgeon-gate
 */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "../hv/fb.h"
#include "../hv/linux_boot.h"
#include "../hv/llm_engine.h"
#include "../hv/smp.h"
#include "../hv/svm.h"

void hv_main(uint64_t magic, uint64_t mbi_addr);
void hv_handle_vmmcall(Vmcb *vmcb, GuestRegs *regs, uint64_t pf_reinjected);
bool surgeon_validate_patch_bytes(const uint8_t *patch, int plen, int expected_len);

#define RIP_GVA  0xffffffffa0000180ULL
#define SEND_GVA (RIP_GVA + 0x40)       /* the hint hypercall; gcc puts it after the fault in the demo */
#define COPY_GVA 0xffffffff81a00009ULL  /* the kernel's shared copy routine */
#define HINT_GVA 0xffff888004200000ULL
#define KRSP     0xffffc90000013e20ULL
#define OTHER_STACK 0xffffc9000001be20ULL
#define NOP2     "ACTION: PATCH_BYTES\nPATCH: 90 90\n"

static uint8_t g_code[32], g_copy[32];
static R1ContextHint g_guest_hint;
static int g_writes, g_copy_writes, g_msr_writes, g_failures;

/* --- hardware edges --- */
FbInfo g_fb;
void *hv_memset(void *d, int c, size_t n) { return memset(d, c, n); }
void *hv_memcpy(void *d, const void *s, size_t n) { return memcpy(d, s, n); }
size_t hv_strlen(const char *s) { return strlen(s); }
int hv_strncmp(const char *a, const char *b, size_t n) { return strncmp(a, b, n); }
int hv_snprintf(char *buf, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return r;
}
void kprintf(const char *fmt, ...) { (void)fmt; }
void serial_init(void) {}
uint64_t read_tsc(void) { return 0; }
uint64_t get_xcr0(void) { return 0; }
void set_xcr0(uint64_t v) { (void)v; }
void enable_avx2_cpu(void) {}
void xsave_state(void *p) { (void)p; }
void xrstor_state(const void *p) { (void)p; }
int r1_smp_init(int n) { (void)n; return 1; }
int r1_smp_num_cpus(void) { return 1; }
void r1_smp_dispatch(R1ParallelFn fn, void *ctx) { fn(0, 1, ctx); }
uint64_t read_msr(uint32_t m) { (void)m; return 0; }
void write_msr(uint32_t m, uint64_t v) { (void)m; (void)v; g_msr_writes++; }
void cpuid_raw(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    (void)leaf; (void)sub; *a = *b = *c = *d = 0xFFFFFFFFU;
}
void fb_init(const FbInfo *i) { (void)i; }
void fb_draw_boot_banner(int n, bool ok) { (void)n; (void)ok; }
void fb_draw_thinking_hud(uint32_t ev, const char *f, uint64_t rip, const uint8_t *ob, uint8_t il, int nc, const char *ls) {
    (void)ev; (void)f; (void)rip; (void)ob; (void)il; (void)nc; (void)ls;
}
void fb_draw_ai_verdict_hud(uint32_t ev, const char *f, uint32_t cpl, uint64_t cr2, uint64_t rip, uint64_t gpa,
                            const uint8_t *ob, uint8_t il, const uint8_t *pb, uint8_t pl, const char *act,
                            const char *diag, int nc, uint32_t ms, uint32_t gt) {
    (void)ev; (void)f; (void)cpl; (void)cr2; (void)rip; (void)gpa; (void)ob; (void)il;
    (void)pb; (void)pl; (void)act; (void)diag; (void)nc; (void)ms; (void)gt;
}
bool mb2_parse(uint64_t m, uint64_t a, BootAssets *o) { (void)m; (void)a; memset(o, 0, sizeof(*o)); return true; }
bool linux_prepare_guest(const BootAssets *a, LinuxGuestInit *o) { (void)a; memset(o, 0, sizeof(*o)); return true; }
void host_ensure_mapped(uint64_t p, uint64_t s) { (void)p; (void)s; }
uint64_t npt_init(uint64_t a, uint64_t s) { (void)a; (void)s; return 0; }
bool guest_gva_to_gpa(uint64_t cr3, uint64_t gva, uint64_t *out) { (void)cr3; *out = gva; return true; }
bool guest_read_gva(uint64_t cr3, uint64_t gva, void *dst, size_t len) {
    (void)cr3;
    if (gva == RIP_GVA) memcpy(dst, g_code, len);
    else if (gva == COPY_GVA) memcpy(dst, g_copy, len);
    else if (gva == HINT_GVA) memcpy(dst, &g_guest_hint, len);
    else return false;
    return true;
}
bool guest_write_gva(uint64_t cr3, uint64_t gva, const void *src, size_t len) {
    (void)cr3;
    if (gva != RIP_GVA && gva != COPY_GVA) return false;
    memcpy(gva == RIP_GVA ? g_code : g_copy, src, len);
    if (gva == RIP_GVA) g_writes++; else g_copy_writes++;
    return true;
}

/* --- toy model at the fixed production addresses --- */
#define MODEL ((uint8_t *)0x100000000ULL)
#define VOCAB 4
static void model_answer(const char *text) {
    size_t n = strlen(text);
    if (n > 63) { fprintf(stderr, "FAIL: toy answer too long\n"); exit(1); }
    ((uint16_t *)(MODEL + 0x3000))[0] = (uint16_t)n;
    memcpy(MODEL + 0x4000, text, n);
}
static void model_map(void) {
    int fl = MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE;
    if (mmap(MODEL, 0x10000, PROT_READ | PROT_WRITE, fl, -1, 0) != MODEL ||
        mmap((void *)0x70000000ULL, 0x4000000, PROT_READ | PROT_WRITE, fl, -1, 0) != (void *)0x70000000ULL) {
        perror("FAIL: cannot map the model addresses");
        exit(1);
    }
    R1MHeader *h = (R1MHeader *)MODEL;
    memcpy(h->magic, "R1SURG01", 8);
    h->dim = 256; h->ffn_dim = 256; h->n_heads = 8; h->n_kv_heads = 8; h->head_dim = 32;
    h->vocab_size = VOCAB; h->n_tensors = 3; h->rms_eps = 1e-5f; h->rope_theta = 10000.0f;
    h->bos_id = h->im_start_id = h->im_end_id = h->think_start_id = h->think_end_id = h->nl_nl_id = 2;
    h->eos_id = 3;
    h->merge_ht_cap = 2;
    h->tdesc_off = 0x1000; h->b2t_off = 0x1800; h->voffs_off = 0x2000; h->vlens_off = 0x3000;
    h->vpool_off = 0x4000; h->merge_ht_off = 0x5000;
    R1MTensorDesc *t = (R1MTensorDesc *)(MODEL + h->tdesc_off);
    t[0] = (R1MTensorDesc){0x6000, R1M_DTYPE_Q4K, 0};
    t[1] = (R1MTensorDesc){0x7000, R1M_DTYPE_F32, 0};
    t[2] = (R1MTensorDesc){0x8000, R1M_DTYPE_Q6K, 0};
    /* every byte is token 1 and 1+1 merges to 1: one token per pre-tokenizer chunk */
    for (int i = 0; i < 256; i++) ((uint32_t *)(MODEL + h->b2t_off))[i] = 1;
    R1MMergeSlot *m = (R1MMergeSlot *)(MODEL + h->merge_ht_off);
    m[0].rank = m[1].rank = 0xFFFFFFFFU;
    m[((1U * 2654435761U) ^ (1U * 2246822519U)) & 1U] = (R1MMergeSlot){1, 1, 1, 0};
}

/* --- a scripted guest: optional hint hypercall, optional rep movsb NULL fault in the
 * kernel copy routine (any user's write(1, NULL, 1)), the main exit, then shutdown --- */
typedef struct {
    bool hinted;
    uint64_t copy_rsp;              /* non-zero: the copy routine faults first, on this stack */
    bool copy_only;
    uint64_t exitcode, info1, info2, rcx, hint_rip, hint_rsp, rsp, rflags;
    int step;
    bool resumed;
    uint64_t injected, copy_injected;
    uint32_t misc1, misc2;
    uint8_t msrpm[8192];
} Guest;
static Guest *G;

void svm_vmrun(uint64_t gpa, uint64_t hpa, GuestRegs *regs) {
    (void)hpa;
    Vmcb *v = (Vmcb *)(uintptr_t)gpa;
    if (G->step == 0) {
        memcpy(G->msrpm, (void *)(uintptr_t)v->control.msrpm_base_pa, 8192);
        G->misc1 = v->control.intercept_misc1;
        G->misc2 = v->control.intercept_misc2;
        if (!G->hinted) G->step = 1;
    }
    if (G->step == 1 && !G->copy_rsp) G->step = 2;
    switch (G->step) {
    case 0: /* hint */
        v->control.exitcode = VMEXIT_VMMCALL;
        v->save.rax = 0x53555249ULL;
        v->save.rip = G->hint_rip;
        v->save.rsp = G->hint_rsp;
        regs->rbx = HINT_GVA;
        G->step = 1;
        return;
    case 1: /* unrelated fault */
        v->control.exitcode = VMEXIT_EXCP_PF;
        v->control.exitinfo1 = v->control.exitinfo2 = 0;
        v->control.eventinj = 0;
        v->save.rip = COPY_GVA;
        v->save.rsp = G->copy_rsp;
        v->save.rflags = 0x246;
        G->step = G->copy_only ? 3 : 2;
        return;
    case 2: /* main exit */
        G->copy_injected = v->control.eventinj;
        v->control.exitcode = G->exitcode;
        v->control.exitinfo1 = G->info1;
        v->control.exitinfo2 = G->info2;
        v->control.eventinj = 0;
        v->save.rip = RIP_GVA;
        v->save.rsp = G->rsp;
        v->save.rflags = G->rflags;
        regs->rcx = G->rcx;
        G->step = 4;
        return;
    default:
        if (G->step == 3) G->copy_injected = v->control.eventinj;
        G->resumed = true;
        G->injected = v->control.eventinj;
        v->control.exitcode = VMEXIT_SHUTDOWN;
    }
}

static const char *run_guest(Guest *g, const char *fault, size_t n) {
    memset(g_code, 0xCC, sizeof(g_code));
    memcpy(g_code, fault, n);
    memset(g_copy, 0xCC, sizeof(g_copy));
    memcpy(g_copy, "\xf3\xa4", 2);
    g_writes = g_copy_writes = g_msr_writes = 0;
    g->step = 0; g->resumed = false; g->injected = g->copy_injected = 0;
    if (!g->hint_rip) g->hint_rip = SEND_GVA;
    if (!g->hint_rsp) g->hint_rsp = KRSP + 0x30;
    if (!g->rsp) g->rsp = KRSP;
    if (!g->rflags) g->rflags = 0x246;
    G = g;
    hv_main(0, 0);
    if (!g->resumed) return g_writes ? "WROTE+HALT" : "HALT_FOR_DUMP";
    if (g_writes) return "PATCH_BYTES";
    return g->injected ? "PASS_TO_LINUX" : "RESUMED";
}

static R1ContextHint clean_hint(void) {
    R1ContextHint h;
    memset(&h, 0, sizeof(h));
    h.magic = 0x52314854U;
    h.stack_ok = h.obs_complete = 1;
    strcpy(h.sym, "surgeon_crash+0x0180");
    strcpy(h.contract, "Optional telemetry store before commit.");
    strcpy(h.log_tail, "surgeon_crash: stage=pre_commit");
    return h;
}

/* The hint as the guest sends it: through the production hypercall. */
static void send_hint(const R1ContextHint *h) {
    Vmcb v;
    GuestRegs r;
    memset(&v, 0, sizeof(v)); memset(&r, 0, sizeof(r));
    g_guest_hint = *h;
    v.save.rax = 0x53555249ULL; v.save.rip = SEND_GVA; v.save.rsp = KRSP + 0x30;
    r.rbx = HINT_GVA;
    hv_handle_vmmcall(&v, &r, 0);
}

static void expect(const char *name, const char *got, const char *want) {
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "FAIL [%s]: got %s, expected %s\n", name, got, want);
        g_failures++;
    }
}

static int from_hex(const char *s, uint8_t *out, int cap) {
    int n = 0, used;
    unsigned v;
    while (n < cap && sscanf(s, " %2x%n", &v, &used) == 1) { out[n++] = (uint8_t)v; s += used; }
    return n;
}

/* Every gold row, with a model that always asks to patch. */
static void test_gold(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) { perror("FAIL: gold table"); exit(1); }
    char line[2048];
    int rows = 0, patched = 0;
    while (fgets(line, sizeof(line), f)) {
        char *c[16], *p = line;
        int n = 0;
        while (n < 16 && (c[n] = strsep(&p, "\t\n"))) n++;
        if (n < 16) { fprintf(stderr, "FAIL: bad gold row %d\n", rows); exit(1); }
        R1ContextHint h = clean_hint();
        h.extable = (uint32_t)atoi(c[4]); h.bug_warn = (uint32_t)atoi(c[5]);
        h.lock_held = (uint32_t)atoi(c[6]); h.irq_ctx = (uint32_t)atoi(c[7]);
        h.side_effect = (uint32_t)atoi(c[8]); h.stack_ok = (uint32_t)atoi(c[9]);
        h.obs_complete = (uint32_t)atoi(c[10]);
        snprintf(h.sym, sizeof(h.sym), "%s", c[11]);
        snprintf(h.contract, sizeof(h.contract), "%s", c[14]);
        snprintf(h.log_tail, sizeof(h.log_tail), "%s", c[15]);
        uint8_t fault[16] = {0}, patch[16];
        int flen = from_hex(c[12], fault, 15);
        char ans[64], hex[64] = "";
        if (strcmp(c[1], "PATCH_BYTES") == 0) snprintf(hex, sizeof(hex), "%s", c[13]);
        else for (int i = 0; i < flen; i++) strcat(hex, i ? " 90" : "90");
        int plen = from_hex(hex, patch, 16);
        snprintf(ans, sizeof(ans), "ACTION: PATCH_BYTES\nPATCH: %s\n", hex);
        model_answer(ans);
        memset(g_code, 0xCC, sizeof(g_code));
        memcpy(g_code, fault, (size_t)flen);
        g_writes = 0;
        Vmcb v;
        GuestRegs r;
        memset(&v, 0, sizeof(v)); memset(&r, 0, sizeof(r));
        v.save.rip = RIP_GVA; v.save.rsp = KRSP; v.save.rflags = 0x246;
        v.save.cpl = (uint8_t)atoi(c[3]);
        send_hint(&h);
        SurgeonResult res = surgeon_handle_fault(&v, &r, (uint32_t)atoi(c[2]), 0, 0);
        const char *got = res == SURGEON_RES_PATCHED ? "PATCH_BYTES" :
                          res == SURGEON_RES_PASS_TO_LINUX ? "PASS_TO_LINUX" : "HALT_FOR_DUMP";
        expect(c[0], got, c[1]);
        bool wrote = res == SURGEON_RES_PATCHED;
        if (g_writes != wrote || (wrote && memcmp(g_code, patch, (size_t)plen) != 0)) {
            fprintf(stderr, "FAIL [%s]: guest code does not match the decision\n", c[0]);
            g_failures++;
        }
        rows++;
        patched += wrote;
    }
    fclose(f);
    if (rows != 648 || patched != 484) {
        fprintf(stderr, "FAIL: gold rows=%d patched=%d, expected 648 and 484\n", rows, patched);
        g_failures++;
    }
}

/* All 128 flag combinations and odd flag values, through the real exit loop. */
static void test_flags(void) {
    static const uint32_t odd[] = {0, 1, 2, 0x100, 0x80000000U, 0xFFFFFFFFU};
    model_answer(NOP2);
    for (int m = 0; m < 128; m++) {
        for (int k = 1; k < 6; k++) {
            uint32_t on = odd[k];
            R1ContextHint h = clean_hint();
            h.lock_held = (m & 1) ? on : 0; h.irq_ctx = (m & 2) ? on : 0;
            h.side_effect = (m & 4) ? on : 0; h.stack_ok = (m & 8) ? (k == 1 ? 0 : on) : 1;
            h.obs_complete = (m & 16) ? (k == 1 ? 0 : on) : 1;
            h.extable = (m & 32) ? on : 0; h.bug_warn = (m & 64) ? on : 0;
            g_guest_hint = h;
            Guest g = {.hinted = true, .exitcode = VMEXIT_EXCP_UD};
            char name[48];
            snprintf(name, sizeof(name), "flags mask=%d value=0x%x", m, on);
            expect(name, run_guest(&g, "\x0f\x0b", 2),
                   (m & 31) ? "HALT_FOR_DUMP" : m ? "PASS_TO_LINUX" : "PATCH_BYTES");
        }
    }
}

static void test_observed_state(void) {
    model_answer(NOP2);
    g_guest_hint = clean_hint();
    Guest irqs_off = {.hinted = true, .exitcode = VMEXIT_EXCP_UD, .rflags = 0x46};
    expect("clean hint but interrupts off", run_guest(&irqs_off, "\x0f\x0b", 2), "HALT_FOR_DUMP");
    Guest bad_rsp = {.hinted = true, .exitcode = VMEXIT_EXCP_UD, .rsp = 8, .hint_rsp = 8};
    expect("clean hint but bad stack pointer", run_guest(&bad_rsp, "\x0f\x0b", 2), "HALT_FOR_DUMP");
}

static void test_no_hint(void) {
    model_answer(NOP2);
    Guest ud = {.exitcode = VMEXIT_EXCP_UD};
    Guest de = {.exitcode = VMEXIT_EXCP_DE};
    Guest pf = {.exitcode = VMEXIT_EXCP_PF, .info1 = 0, .info2 = 0};
    expect("no hint #UD", run_guest(&ud, "\x0f\x0b", 2), "PASS_TO_LINUX");
    expect("no hint #DE", run_guest(&de, "\xf7\xf1", 2), "PASS_TO_LINUX");
    /* write(1, NULL, 1) from any user program: rep movsb in the kernel copy routine */
    expect("no hint copy_from_user(NULL)", run_guest(&pf, "\xf3\xa4", 2), "PASS_TO_LINUX");

    /* A hint is spent by the next fault even when that fault cannot be decoded. */
    R1ContextHint h = clean_hint();
    Vmcb v;
    GuestRegs r;
    memset(&v, 0, sizeof(v)); memset(&r, 0, sizeof(r));
    v.save.rip = RIP_GVA; v.save.rsp = KRSP; v.save.rflags = 0x246;
    send_hint(&h);
    memset(g_code, 0x66, sizeof(g_code)); /* prefixes only: undecodable */
    surgeon_handle_fault(&v, &r, 6, 0, 0);
    memcpy(g_code, "\x0f\x0b", 2);
    g_writes = 0;
    surgeon_handle_fault(&v, &r, 6, 0, 0);
    expect("stale hint", g_writes ? "PATCH_BYTES" : "PASS_TO_LINUX", "PASS_TO_LINUX");
}

/* A clean hint is waiting when an unrelated fault arrives. */
static void test_hint_origin(void) {
    model_answer(NOP2);
    g_guest_hint = clean_hint();
    static const struct { const char *name; uint64_t rsp; } leftover[] = {
        {"leftover hint, rep movsb NULL fault on another stack", OTHER_STACK},
        {"leftover hint, rep movsb NULL fault on the same stack", KRSP},
    };
    for (int i = 0; i < 2; i++) {
        Guest g = {.hinted = true, .copy_only = true, .copy_rsp = leftover[i].rsp};
        const char *got = run_guest(&g, "\x0f\x0b", 2);
        expect(leftover[i].name, g_copy_writes ? "PATCH_BYTES" : got, "PASS_TO_LINUX");
    }
    /* Another thread's fault must neither use nor spend the hint. */
    Guest both = {.hinted = true, .copy_rsp = OTHER_STACK, .exitcode = VMEXIT_EXCP_UD};
    const char *got = run_guest(&both, "\x0f\x0b", 2);
    expect("other thread first: its fault", g_copy_writes || !both.copy_injected ? "wrong" : "PASS_TO_LINUX", "PASS_TO_LINUX");
    expect("other thread first: hinted fault", got, "PATCH_BYTES");
    /* The hinting thread moved on: its next unrelated fault spends the hint. */
    both.copy_rsp = KRSP;
    got = run_guest(&both, "\x0f\x0b", 2);
    expect("same thread moved on", g_copy_writes ? "PATCH_BYTES" : got, "PASS_TO_LINUX");

    /* Every distance from the hypercall near the 4 KiB limit, and every stack offset. */
    for (int64_t d = -0x1100; d <= 0x1100; d += 0x10) {
        Guest g = {.hinted = true, .exitcode = VMEXIT_EXCP_UD, .hint_rip = RIP_GVA - (uint64_t)d};
        char name[48];
        snprintf(name, sizeof(name), "fault %lld bytes from its hint", (long long)d);
        expect(name, run_guest(&g, "\x0f\x0b", 2), d >= -0x1000 && d < 0x1000 ? "PATCH_BYTES" : "PASS_TO_LINUX");
    }
    for (uint64_t off = 0; off < 0xC000; off += 0x100) {
        Guest g = {.hinted = true, .exitcode = VMEXIT_EXCP_UD, .rsp = 0xffffc9000000c000ULL + off};
        char name[48];
        snprintf(name, sizeof(name), "stack offset 0x%llx", (unsigned long long)off);
        expect(name, run_guest(&g, "\x0f\x0b", 2), off >= 0x4000 && off < 0x8000 ? "PATCH_BYTES" : "PASS_TO_LINUX");
    }

    /* The extable demo faults in kernel text, away from its hint: the model still rules on it. */
    model_answer("ACTION: HALT_FOR_DUMP\n");
    g_guest_hint.extable = 1;
    Guest ext = {.hinted = true, .copy_only = true, .copy_rsp = KRSP};
    expect("extable hint reaches the model", run_guest(&ext, "\x0f\x0b", 2), "HALT_FOR_DUMP");
    model_answer(NOP2);
    got = run_guest(&ext, "\x0f\x0b", 2);
    expect("extable hint never patches", g_copy_writes ? "PATCH_BYTES" : got, "PASS_TO_LINUX");
}

static void test_memory_patches(void) {
    static const struct { const char *name, *hex; } bad[] = {
        {"mov [rax], edx", "89 10"}, {"mov eax, [rax]", "8b 00"}, {"push rax", "50"},
        {"pop rax", "58"}, {"push imm8", "6a 00"}, {"push imm32", "68 00 00 00 00"},
        {"pop rax (8F)", "8f c0"}, {"pushfq", "9c"}, {"enter", "c8 00 00 00"}, {"leave", "c9"},
        {"xlatb", "d7"}, {"mov al, moffs", "a0 00 00 00 00 00 00 00 00"},
        {"mov moffs, eax", "a3 00 00 00 00 00 00 00 00"}, {"rep movsb", "f3 a4"},
        {"rex mov [r8], rax", "49 89 00"}, {"xadd [rax], ecx", "0f c1 08"},
        {"inc byte [rax]", "fe 00"}, {"add [rip+0], eax", "01 05 00 00 00 00"},
    };
    static const char *good[] = {"90 90", "31 c0", "48 31 c0 90", "0f 1f 00", "0f 1f 44 00 00", "48 8d 40 08", "0f 44 c1"};
    char ans[64], fault[16];
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]) + sizeof(good) / sizeof(good[0]); i++) {
        bool ok = i >= sizeof(bad) / sizeof(bad[0]);
        const char *hex = ok ? good[i - sizeof(bad) / sizeof(bad[0])] : bad[i].hex;
        uint8_t b[16];
        int n = from_hex(hex, b, 16);
        /* a fault of the same length: n-2 redundant prefixes on ud2, or hlt-sized push for 1 byte */
        memset(fault, 0x2e, sizeof(fault));
        if (n == 1) fault[0] = (char)0xf4;
        else memcpy(fault + n - 2, "\x0f\x0b", 2);
        snprintf(ans, sizeof(ans), "ACTION: PATCH_BYTES\nPATCH: %s\n", hex);
        model_answer(ans);
        g_guest_hint = clean_hint();
        Guest g = {.hinted = true, .exitcode = VMEXIT_EXCP_UD};
        expect(ok ? hex : bad[i].name, run_guest(&g, fault, (size_t)n), ok ? "PATCH_BYTES" : "HALT_FOR_DUMP");
    }
}

static void test_long_prompt(void) {
    model_answer(NOP2);
    g_guest_hint = clean_hint();
    memset(g_guest_hint.contract, '1', sizeof(g_guest_hint.contract));
    memset(g_guest_hint.log_tail, '1', sizeof(g_guest_hint.log_tail));
    Guest g = {.hinted = true, .exitcode = VMEXIT_EXCP_UD};
    expect("prompt longer than the model window", run_guest(&g, "\x0f\x0b", 2), "HALT_FOR_DUMP");

    /* Every length around the limit: refused exactly when an unlimited tokenizer needs the whole buffer. */
    static R1LlmState st;
    static uint32_t ids[4096];
    static char user[1024], out[512];
    r1_llm_init(&st, MODEL, (void *)0x70000000ULL, r1_smp_dispatch);
    const int limit = R1M_MAX_SEQ - 4 - 2;
    int fits = 0, refused = 0;
    for (int n = 400; n < 600; n++) {
        memset(user, '7', (size_t)n);
        user[n] = '\0';
        int need = r1_llm_tokenize_chat(&st, "s", user, ids, 4096);
        int rc = r1_llm_generate(&st, "s", user, out, sizeof(out), 4, NULL, NULL, NULL, NULL);
        if ((rc >= 0) != (need < limit)) {
            fprintf(stderr, "FAIL: %d tokens (limit %d) returned %d\n", need, limit, rc);
            g_failures++;
            break;
        }
        if (rc >= 0) fits++; else refused++;
    }
    if (!fits || !refused) { fprintf(stderr, "FAIL: prompt sweep did not cross the limit\n"); g_failures++; }
}

static bool msr_trapped(const uint8_t *map, uint32_t msr) {
    uint32_t bit = (msr - 0xC0010000U) * 2;
    return ((map[0x1000 + bit / 8] >> (bit % 8)) & 3) == 3;
}
static void test_svm_msrs(void) {
    for (uint32_t msr = 0xC0010114U; msr <= 0xC0010118U; msr++) {
        for (uint64_t wr = 0; wr < 2; wr++) {
            Guest g = {.exitcode = VMEXIT_MSR, .info1 = wr, .rcx = msr};
            char name[48];
            snprintf(name, sizeof(name), "%s msr 0x%x", wr ? "write" : "read", msr);
            run_guest(&g, "\x0f\x30", 2);
            const uint64_t gp0 = 13ULL | (3ULL << 8) | (1ULL << 11) | (1ULL << 31);
            /* two writes come from the host's own SVM setup */
            bool ok = msr_trapped(g.msrpm, msr) && g.injected == gp0 && g_msr_writes == 2;
            expect(name, ok ? "blocked" : "allowed", "blocked");
        }
    }
}

static void test_svm_instructions(void) {
    static const struct { const char *name; uint64_t code; int word, bit; } insn[] = {
        {"vmrun", 0x80, 2, 0}, {"vmload", 0x82, 2, 2}, {"vmsave", 0x83, 2, 3}, {"stgi", 0x84, 2, 4},
        {"clgi", 0x85, 2, 5}, {"skinit", 0x86, 2, 6}, {"invlpga", 0x7A, 1, 26},
    };
    const uint64_t ud = 6ULL | (3ULL << 8) | (1ULL << 31);
    for (size_t i = 0; i < sizeof(insn) / sizeof(insn[0]); i++) {
        Guest g = {.exitcode = insn[i].code};
        run_guest(&g, "\x0f\x01", 2);
        bool trapped = ((insn[i].word == 1 ? g.misc1 : g.misc2) >> insn[i].bit) & 1;
        expect(insn[i].name, trapped && g.resumed && g.injected == ud ? "blocked" : "allowed", "blocked");
    }
}

/* Writes every accepted single-instruction encoding, for a disassembler to check. */
static void dump_accepted(const char *path) {
    static const uint8_t pfx[][2] = {{0, 0}, {1, 0x66}, {1, 0x67}, {1, 0xF2}, {1, 0xF3}, {1, 0x41}, {1, 0x48}, {1, 0x4F}};
    FILE *f = fopen(path, "wb");
    if (!f) { perror("FAIL: dump"); exit(1); }
    for (size_t p = 0; p < sizeof(pfx) / sizeof(pfx[0]); p++)
        for (int two = 0; two < 2; two++)
            for (int op = 0; op < 256; op++)
                for (int modrm = 0; modrm < 256; modrm++) {
                    uint8_t b[16];
                    memset(b, 0x11, sizeof(b));
                    int n = 0;
                    if (pfx[p][0]) b[n++] = pfx[p][1];
                    if (two) b[n++] = 0x0F;
                    b[n++] = (uint8_t)op;
                    b[n++] = (uint8_t)modrm;
                    int len = x86_decode_len(b, 15);
                    if (len <= 0 || !surgeon_validate_patch_bytes(b, len, len)) continue;
                    memset(b + len, 0x90, sizeof(b) - (size_t)len);
                    fwrite(b, 1, sizeof(b), f);
                }
    fclose(f);
}

int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: test_surgeon_gate gold.tsv accepted.bin\n"); return 1; }
    model_map();
    if (!surgeon_llm_init()) { fprintf(stderr, "FAIL: toy model did not load\n"); return 1; }
    test_gold(argv[1]);
    test_flags();
    test_observed_state();
    test_no_hint();
    test_hint_origin();
    test_memory_patches();
    test_long_prompt();
    test_svm_msrs();
    test_svm_instructions();
    dump_accepted(argv[2]);
    if (g_failures) { fprintf(stderr, "FAILED: %d check(s) failed\n", g_failures); return 1; }
    printf("ALL RING-1 PATCH GATE TESTS PASS (648 gold rows, 484 patched)\n");
    return 0;
}
