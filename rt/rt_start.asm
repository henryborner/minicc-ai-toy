; =============================================================================
;  MiniOS MiniCC shared runtime - UMP1 startup (Ring 3, base 0x00400000)
;  100% original MIT code.
;
;  Layout:
;    0x00400000  UMP1 header (24 bytes)
;    0x00400018  u32 user_main_addr (patched by MiniCC in blob mode)
;    0x0040001C  u32 rt_magic = 0x4D435254 ("MCRT")
;    0x00400020  _start
; =============================================================================
        BITS 32

        global _start
        global _ump_header
        global _rt_user_main
        global _rt_magic_slot

        extern rt_init
        extern rt_fini
        extern __entry_offset
        extern __image_size
        extern __bss_size
        extern __init_array_start
        extern __init_array_end

%ifndef RT_BLOB_MODE
        extern main
%endif

        section .ump_header
_ump_header:
        db 'U', 'M', 'P', '1'
        dd __entry_offset
        dd __image_size
        dd __bss_size
        dd 0x00100000               ; heap request hint (kernel uses its own)
        dd 0x00000000               ; ro_size = 0: private pages, no MPY overlap
_rt_user_main:
%ifdef RT_BLOB_MODE
        dd 0                        ; patched by MiniCC to the user's main()
%else
        dd main                     ; direct-link mode keeps a useful value here
%endif
_rt_magic_slot:
        dd 0x4D435254               ; "MCRT"

        section .text
_start:
        cld

        ; IEEE-754 53-bit precision, masked exceptions.
        fninit
        fldcw   [rt_fpu_cw]

        ; The kernel pushes argc at [esp] and argv at [esp+4] below the user
        ; stack top.  The stack lives at 0x1900000..0x1940000 and the heap
        ; starts at 0x1A00000; anything at or above the heap is not a task
        ; stack, so fall back to an empty argv there.
        xor     eax, eax
        mov     edx, rt_empty_argv
        cmp     esp, 0x01A00000
        jae     .no_args
        mov     eax, [esp]
        lea     edx, [esp + 4]
.no_args:
        ; Build a 16-byte aligned main(argc, argv) frame and keep it in place.
        and     esp, 0xFFFFFFF0
        sub     esp, 8
        push    edx                 ; argv
        push    eax                 ; argc

        call    rt_init

        ; Run C++ global constructors registered in .init_array.
        mov     esi, __init_array_start
        mov     edi, __init_array_end
.init_loop:
        cmp     esi, edi
        jae     .init_done
        call    dword [esi]
        add     esi, 4
        jmp     .init_loop
.init_done:

%ifdef RT_BLOB_MODE
        call    dword [0x00400018]
%else
        call    main
%endif

        ; Preserve main's return value while flushing stdio streams.
        push    eax
        sub     esp, 12
        call    rt_fini
        add     esp, 12
        pop     eax

        mov     ebx, eax
        mov     eax, 11             ; SYS_EXIT_STATUS
        int     0x80
.hang:
        pause
        jmp     .hang

        section .rodata
        align 4
rt_fpu_cw:
        dw      0x027F
        align 4
rt_empty_argv:
        dd      0
