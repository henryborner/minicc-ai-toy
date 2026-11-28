; =============================================================================
;  MiniOS MiniCC shared runtime - ISO C23 <setjmp.h> (i386 cdecl).
;  100% original MIT code.
;
;  jmp_buf is `unsigned int[6]`:
;     env[0] = ebx            env[1] = esi            env[2] = edi
;     env[3] = ebp            env[4] = esp after setjmp returns
;     env[5] = return eip
;
;  longjmp() restores the callee-saved register set plus the caller's stack
;  pointer, then jumps back to the instruction after the original setjmp()
;  call.  Per ISO C 7.13.2.1p2 a second argument of 0 is turned into 1.
; =============================================================================
        BITS 32

        section .text

        global setjmp:function
        global longjmp:function

; int setjmp(jmp_buf env)
setjmp:
        mov     eax, [esp + 4]      ; env
        mov     [eax + 0], ebx
        mov     [eax + 4], esi
        mov     [eax + 8], edi
        mov     [eax + 12], ebp
        lea     ecx, [esp + 4]      ; caller's esp once this call returns
        mov     [eax + 16], ecx
        mov     ecx, [esp]          ; return address of the setjmp() call
        mov     [eax + 20], ecx
        xor     eax, eax            ; ISO C 7.13.2.1: initial return is 0
        ret

; void longjmp(jmp_buf env, int val)
longjmp:
        mov     ecx, [esp + 4]      ; env
        mov     eax, [esp + 8]      ; val
        test    eax, eax
        jnz     .have_val
        mov     eax, 1              ; longjmp(env, 0) resumes with 1
.have_val:
        mov     ebx, [ecx + 0]
        mov     esi, [ecx + 4]
        mov     edi, [ecx + 8]
        mov     ebp, [ecx + 12]
        mov     esp, [ecx + 16]
        jmp     dword [ecx + 20]
