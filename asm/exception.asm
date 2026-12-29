[BITS 64]
section .text
    extern isr_exception_handler

    global exception_0
    global exception_1
    global exception_2
    global exception_3
    global exception_4
    global exception_5
    global exception_6
    global exception_7
    global exception_8
    global exception_9
    global exception_10
    global exception_11
    global exception_12
    global exception_13
    global exception_14
    global exception_15
    global exception_16
    global exception_17
    global exception_18
    global exception_19
    global exception_20
    global exception_21
    global exception_22
    global exception_23
    global exception_24
    global exception_25
    global exception_26
    global exception_27
    global exception_28
    global exception_29
    global exception_30
    global exception_31
    global exception_128

; Fixed REGISTERS layout (low address -> high address):
;   r15 r14 r13 r12 r11 r10 r9 r8 rbp rdi rsi rdx rcx rbx rax
;   int_no err_code rip cs rflags rsp ss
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

%macro CALL_ISR 0
    mov rdi, rsp            ; REGISTERS * argument
    mov rbx, rsp            ; keep frame pointer across the call (callee-saved)
    and rsp, -16            ; SysV: RSP 16-byte aligned before call
    call isr_exception_handler
    mov rsp, rbx
%endmacro

; No-error-code stub: synthesize err_code=0, then push int_no.
%macro ISR_NOERR 1
exception_%1:
    cli
    push qword 0
    push qword %1
    jmp exception_handler
%endmacro

; Error-code stub: CPU already pushed err_code; only push int_no.
%macro ISR_ERR 1
exception_%1:
    cli
    push qword %1
    jmp exception_handler
%endmacro

ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7

; Vector 8 (#DF) uses IST1: the CPU always pushed a full SS:RSP frame.
exception_8:
    cli
    push qword 8
    jmp exception_handler_ist

ISR_NOERR 9
ISR_ERR 10
ISR_ERR 11
ISR_ERR 12
ISR_ERR 13
ISR_ERR 14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR 17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR 21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR 29
ISR_ERR 30
ISR_NOERR 31
ISR_NOERR 128

; On entry here the stack already has:
;   [rsp] int_no, [rsp+8] err_code, [rsp+16] rip, [rsp+24] cs, ...
exception_handler:
    ; CPL0 interrupts without an IST switch push only RIP, CS, RFLAGS.
    ; CPL3 interrupts push the full SS:RSP, RFLAGS, CS, RIP frame.
    test qword [rsp + 24], 3
    jnz .have_full_frame

    ; Kernel-mode entry: build a full frame in a scratch area below the
    ; original 3-qword frame, which stays untouched for iretq on return.
    push rax                    ; save interrupted RAX; rsp = C - 8
    sub rsp, 56                 ; scratch 7-qword frame at P = C - 64
    mov rax, [rsp + 64]         ; int_no
    mov [rsp + 0], rax
    mov rax, [rsp + 72]         ; err_code
    mov [rsp + 8], rax
    mov rax, [rsp + 80]         ; rip
    mov [rsp + 16], rax
    mov rax, [rsp + 88]         ; cs
    mov [rsp + 24], rax
    mov rax, [rsp + 96]         ; rflags
    mov [rsp + 32], rax
    mov rax, [rsp + 104]        ; pre-interrupt rsp = original frame + 24
    mov [rsp + 40], rax
    mov qword [rsp + 48], 0x10  ; kernel ss
    mov rax, [rsp + 56]         ; restore interrupted RAX
    jmp .save_regs

.have_full_frame:
    ; User-mode or IST frame already has int_no, err_code, rip, cs, rflags, rsp, ss.
.save_regs:
    SAVE_GPRS
    CALL_ISR
    RESTORE_GPRS
    add rsp, 16                 ; drop int_no, err_code; rsp -> rip

    ; CPL3 returns use the full 5-qword iret frame. For the synthesized
    ; CPL0 frame, skip the scratch frame and iretq the original 3-qword frame
    ; so RSP is restored to its pre-interrupt value.
    test qword [rsp + 8], 3
    jz .kernel_return
    iretq

.kernel_return:
    add rsp, 64
    iretq

; Vector 8 on IST1: always a full CPU frame.
exception_handler_ist:
    SAVE_GPRS
    CALL_ISR
    RESTORE_GPRS
    add rsp, 16
    iretq
