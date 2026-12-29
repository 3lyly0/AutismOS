[BITS 64]
section .text
    extern syscall_handler
    global syscall_int_0x80

; Fixed 64-bit REGISTERS layout (low address -> high address):
;   r15 r14 r13 r12 r11 r10 r9 r8 rbp rdi rsi rdx rcx rbx rax
;   int_no err_code rip cs rflags rsp ss
;
; On a ring-3 -> ring-0 interrupt the CPU pushes the full 5-qword IRET frame
; (RIP, CS, RFLAGS, RSP, SS). After pushing err_code and int_no the stack
; matches REGISTERS once SAVE_GPRS runs. Same-privilege (CPL0) int 0x80 is
; not supported by this stub and is never issued (runtime ring-3 is deferred).
%macro SAVE_GPRS 0
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
%endmacro

%macro RESTORE_GPRS 0
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
%endmacro

; Syscall handler for int 0x80 (DPL3 gate installed by idt.c).
; No swapgs yet: GS base is not used. 64-bit mode ignores DS/ES for flat
; addressing, so segment registers are left untouched.
syscall_int_0x80:
    cli
    push qword 0                ; synthesized error code
    push qword 0x80             ; interrupt number
    SAVE_GPRS
    mov rbx, rsp                ; frame base across call
    mov rdi, rsp                ; REGISTERS * argument
    and rsp, -16                ; SysV: RSP 16-byte aligned before call
    call syscall_handler
    mov rsp, rbx                ; handler may have updated regs->rax

    RESTORE_GPRS
    add rsp, 16                 ; drop int_no, err_code; rsp -> rip
    iretq
