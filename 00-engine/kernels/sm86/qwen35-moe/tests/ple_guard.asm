; gg_parse_ple_mem on every file in a list, each placed so that it ends at an
; unreadable page. For test_ple_guard.py.
;   stdin : repeated { u32 bytes, file bytes }
;   stdout: per file, 'R' for fail_gguf or 'A' + base offset, rows, row bytes (3 u64)
; A read past either end of a file kills the process.
bits 64
default rel
%include "gguf_qwen35.asm"
%define ROOM (1<<20)
section .bss
len: resd 1
saved: resq 1
out: resb 32
alignb 4096
below: resb 4096
room: resb ROOM
above: resb 4096
section .text
global _start
_start:
    lea rdi,[below]
    call guard
    lea rdi,[above]
    call guard
.next:
    lea rsi,[len]
    mov edx,4
    call read
    test eax,eax
    jz .done
    mov edx,[len]
    lea rsi,[above]
    sub rsi,rdx
    push rsi
    call read
    pop rdi
    mov esi,[len]
    push rdi
    mov [saved],rsp
    call gg_parse_ple_mem
    pop rdi
    mov byte [out],'A'
    mov rax,[ple_table_base]
    sub rax,rdi
    mov [out+1],rax
    mov rax,[ple_table_rows]
    mov [out+9],rax
    mov rax,[ple_row_bytes]
    mov [out+17],rax
    mov edx,25
.write:
    mov eax,1
    mov edi,1
    lea rsi,[out]
    syscall
    jmp .next
.done:
    mov eax,60
    xor edi,edi
    syscall
fatal:                                  ; fail_gguf ends here
    mov rsp,[saved]
    pop rdi
    mov byte [out],'R'
    mov edx,1
    jmp _start.write
guard:
    mov eax,10                          ; mprotect(page, 4096, PROT_NONE)
    mov esi,4096
    xor edx,edx
    syscall
    test eax,eax
    jnz bad
    ret
read:                                   ; all of rdx bytes, or 0 at end of input
    mov r8,rdx
.more:
    xor eax,eax
    xor edi,edi
    syscall
    test rax,rax
    jle .end
    add rsi,rax
    sub rdx,rax
    jnz .more
    mov eax,r8d
    ret
.end:
    cmp rdx,r8
    jne bad
    xor eax,eax
    ret
bad:
    mov eax,60
    mov edi,3
    syscall
sys_openat_ro:                          ; file paths are not used here
sys_fstat:
sys_mmap_file:
sys_close:
    mov rax,-1
    ret
