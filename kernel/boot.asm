bits 32

section .multiboot
align 4
    dd 0x1BADB002
    dd 0x00000007
    dd -(0x1BADB002 + 0x00000007)

    dd 0
    dd 0
    dd 0
    dd 0
    dd 0
    dd 0
    dd 640
    dd 480
    dd 32

section .data
isr_table:
%assign i 0
%rep 32
    dd isr %+ i
%assign i i+1
%endrep

section .text
global _start
global kbd_handler
global read_port
global read_port16
global write_port
global write_port16
global load_idt
global timer_handler
global syscall_handler
global isr_table
global mouse_handler
global switch_to

extern kernel_main
extern kbd_handler_main
extern timer_callback
extern mouse_callback
extern bss_start
extern bss_end
extern syscall_dispatch
extern kernel_esp_save
extern exit_requested
extern jump_to_terminal
extern exception_handler_main

%macro ISR_NOERR 1
isr%1:
    push dword 0
    push dword %1
    jmp isr_common
%endmacro

%macro ISR_ERR 1
isr%1:
    push dword %1
    jmp isr_common
%endmacro

ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR   29
ISR_ERR   30
ISR_NOERR 31

isr_common:
    cld
    call exception_handler_main
.hang:
    cli
    hlt
    jmp .hang

read_port:
    mov edx, [esp + 4]
    in al, dx
    ret

read_port16:
    mov edx, [esp + 4]
    in ax, dx
    ret

write_port:
    mov edx, [esp + 4]
    mov al, [esp + 8]
    out dx, al
    ret

write_port16:
    mov edx, [esp + 4]
    mov ax, [esp + 8]
    out dx, ax
    ret

load_idt:
    mov edx, [esp + 4]
    lidt [edx]
    sti
    ret

kbd_handler:
    cld
    pusha
    call kbd_handler_main
    popa
    iretd

timer_handler:
    cld
    pusha
    call timer_callback
    popa
    iretd

mouse_handler:
    cld
    pusha
    call mouse_callback
    popa
    iretd

switch_to:
    mov eax, [esp+4]
    mov edx, [esp+8]

    push ebp
    push ebx
    push esi
    push edi

    mov [eax], esp
    mov esp, edx

    pop edi
    pop esi
    pop ebx
    pop ebp
    ret

syscall_handler:
    push eax
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    pop eax

    cld
    pusha
    sti                   ; Re-enable interrupts during the syscall
    mov eax, [esp + 28]   ; syscall number
    mov ebx, [esp + 16]   ; arg1
    mov ecx, [esp + 24]   ; arg2
    mov edx, [esp + 20]   ; arg3
    push edx
    push ecx
    push ebx
    push eax
    call syscall_dispatch
    add esp, 16
    mov [esp + 28], eax   ; return value

    mov eax, [exit_requested]
    test eax, eax
    jnz .do_exit

    popa

    ; Restore user data segments before returning to ring 3
    push eax
    mov ax, 0x2B
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    pop eax
    iretd

.do_exit:
    mov dword [exit_requested], 0
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov esp, [kernel_esp_save]
    call jump_to_terminal
    hlt

_start:
    cli
    mov esp, 0x90000       ; Initial stack

    push ebx               ; arg2: Multiboot info pointer
    push eax               ; arg1: Multiboot magic

    ; Zero BSS. rep stosd counts dwords, not bytes.
    mov edi, bss_start
    mov ecx, bss_end
    sub ecx, edi
    shr ecx, 2
    xor eax, eax
    rep stosd

    call kernel_main
    hlt

section .bss
align 16
resb 8192
stack_space:
