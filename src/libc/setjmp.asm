bits 32

section .text
global setjmp
global longjmp

; int setjmp(jmp_buf env)
; Saves ebx, esi, edi, ebp, caller's esp, and return eip
setjmp:
    mov eax, [esp + 4]      ; env pointer
    mov [eax + 0],  ebx
    mov [eax + 4],  esi
    mov [eax + 8],  edi
    mov [eax + 12], ebp
    lea ecx, [esp + 4]      ; caller esp before return addr
    mov [eax + 16], ecx
    mov ecx, [esp]          ; return address (eip)
    mov [eax + 20], ecx
    xor eax, eax            ; return 0
    ret

; void longjmp(jmp_buf env, int val)
longjmp:
    mov edx, [esp + 4]      ; env pointer
    mov eax, [esp + 8]      ; val
    test eax, eax
    jnz .nonzero
    mov eax, 1              ; longjmp never returns 0
.nonzero:
    mov ebx, [edx + 0]
    mov esi, [edx + 4]
    mov edi, [edx + 8]
    mov ebp, [edx + 12]
    mov esp, [edx + 16]
    jmp dword [edx + 20]
