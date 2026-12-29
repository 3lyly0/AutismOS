[BITS 64]
section .text
    global user_program_start
    global user_program_end

; User mode program (64-bit scaffolding)
; This code runs in Ring 3 and makes int 0x80 syscalls.
user_program_start:
    ; First syscall - SYS_WRITE
    lea rbx, [rel msg1]         ; RBX = address of msg1 (RIP-relative)
    mov eax, 1                  ; syscall number
    int 0x80                    ; make syscall

    ; Second syscall - SYS_WRITE
    lea rbx, [rel msg2]         ; RBX = address of msg2 (RIP-relative)
    mov eax, 1
    int 0x80

    ; Loop forever
.loop:
    jmp .loop

; Messages (part of the program)
msg1:
    db "Hello from Ring 3 (user mode)!", 10, 0

msg2:
    db "Syscall completed successfully!", 10, 0

user_program_end:
