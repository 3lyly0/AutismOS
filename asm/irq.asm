[BITS 64]
section .text
    extern isr_irq_handler
    extern task_scheduler_tick

    global irq_0_with_task_switch
    global irq_1
    global irq_2
    global irq_3
    global irq_4
    global irq_5
    global irq_6
    global irq_7
    global irq_8
    global irq_9
    global irq_10
    global irq_11
    global irq_12
    global irq_13
    global irq_14
    global irq_15

; Fixed 64-bit REGISTERS layout (low address -> high address):
;   r15 r14 r13 r12 r11 r10 r9 r8 rbp rdi rsi rdx rcx rbx rax
;   int_no err_code rip cs rflags rsp ss
;
; In 64-bit (long) mode the CPU unconditionally pushes the full 5-qword
; IRET frame (RIP, CS, RFLAGS, RSP, SS), even for same-privilege interrupts.
; The stubs push err_code and int_no, then SAVE_GPRS builds the exact
; REGISTERS frame consumed by the C handlers. iretq pops the full 5-qword
; frame and restores RSP as well.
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

irq_handler:
    SAVE_GPRS
    mov rbx, rsp                ; frame base (callee-saved across call)
    mov rdi, rsp                ; REGISTERS * argument
    and rsp, -16                ; SysV: RSP 16-byte aligned before call
    call isr_irq_handler
    mov rsp, rbx                ; back to frame base
    RESTORE_GPRS
    add rsp, 16                 ; drop int_no, err_code; rsp -> rip
    iretq

; Special handler for timer interrupt (IRQ0) with task switching.
; Dispatches through isr_irq_handler (timer tick handler + single EOI), then
; calls task_scheduler_tick(REGISTERS *) and switches to the returned frame
; pointer in RAX.
irq_0_with_task_switch:
    cli
    push qword 0                ; synthesized error code
    push qword 32               ; IRQ0 = vector 32
    SAVE_GPRS
    mov rbx, rsp                ; frame base across both calls
    mov rdi, rsp
    and rsp, -16
    call isr_irq_handler
    mov rdi, rbx                ; current frame base for scheduler tick
    and rsp, -16
    call task_scheduler_tick
    mov rsp, rax                ; switch to returned frame (may be same)
    RESTORE_GPRS
    add rsp, 16                 ; drop int_no, err_code; rsp -> rip
    iretq


%macro IRQ 2
  global irq_%1
  irq_%1:
    cli
    push qword 0
    push qword %2
    jmp irq_handler
%endmacro


IRQ 1, 33
IRQ 2, 34
IRQ 3, 35
IRQ 4, 36
IRQ 5, 37
IRQ 6, 38
IRQ 7, 39
IRQ 8, 40
IRQ 9, 41
IRQ 10, 42
IRQ 11, 43
IRQ 12, 44
IRQ 13, 45
IRQ 14, 46
IRQ 15, 47
