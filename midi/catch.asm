; Resident part of MIDCATCH and A2MIDI: catches accesses to the MIDI port in two ways.
;
; MIDCATCH only counts them. With DRIVER defined, this is the resident part of A2MIDI. Then
; each MIDI byte goes to the engine in extended memory, see call_engine.
;
; emm_handler is called by EMM386 in protected mode when a real-mode program uses the
; port. It acts as an empty MIDI port, so SBEINIT doesn't see these accesses.
; nmi_handler gets the NMI that the card causes, if it reaches the real-mode vector. It
; only counts and then calls the previous handler.
; int21_handler sees the DOS calls of games. DOS extenders pass them on to real mode. It
; calls scan_memory in pmscan.c, which looks for the interrupt tables of the games. INT 67h,
; which extenders use to switch to protected mode, must stay as it is: with SBEINIT, the PC
; crashes otherwise.
; pm_nmi_handler gets the NMI while a game runs in protected mode. It counts and then jumps
; to the handler of SBEINIT. How it gets there is explained at struct pm_catch in pmscan.h.
; The real-mode interrupts that lead back to a switch to protected mode call arm_switch.
;
; Copyright (c) 2026 Alexander Schmidt
; SPDX-License-Identifier: MIT

; The order matters: .model before .386 makes 16 bit segments.
.model small
.386p

        extrn   scan_memory_:far

STACK_SIZE  equ 1024
TABLES_SIZE equ 544             ; PM_TABLES_SIZE in pmscan.h

ifdef DRIVER
; Everything that stays in memory comes first in the program, see the linker's options in the
; makefile. The names are those of the C compiler with -nd=RES.
RES_DATA segment word public use16 'FAR_DATA'
RES_DATA ends
RES_BSS segment word public use16 'FAR_DATA'
RES_BSS ends
RES_GROUP group RES_DATA, RES_BSS
C_DATA      equ RES_GROUP
RES_BSS segment
else
C_DATA      equ DGROUP
        .data?
endif
            even
scan_stack  db  STACK_SIZE dup (?)      ; the C code needs its stack in the data segment
stack_top   label word
ifdef DRIVER
RES_BSS ends
endif
        .code

; The class must not end in CODE. The linker would merge the segment with the main program's
; code, and it wouldn't start at offset 0 any more.
RESIDENT segment para public use16 'RESIDENT'
        assume  cs:RESIDENT, ds:RESIDENT

; Must match struct catch_data in catch.h. The signature must be at offset 0.
        public  _catch_data
_catch_data label byte
ifdef DRIVER
signature   db  'A2MIDI11'
else
signature   db  'MIDCATC9'
endif
port_table  dw  0, offset emm_handler       ; data port, set by the main program
            dw  0, offset emm_handler       ; command port
old_nmi     dd  0
hcfg_port   dw  0
emm_reads   dw  0
emm_writes  dw  0
emm_next    dw  0
emm_bytes   db  16 dup (0)
nmi_count   dw  0
nmi_device  dw  8 dup (0)
nmi_other   dw  0
nmi_next    dw  0
nmi_bytes   db  16 dup (0)
nmi_hcfg    dd  0
old_int21   dd  0
dos_calls   dw  0
            public  _catch_tables
_catch_tables label byte
            db  TABLES_SIZE dup (0)

; Must match struct pm_catch in pmscan.h
        public  _catch_pm
_catch_pm   label byte
            db  'PMC9'
pm_old      dd  0
            dw  0
pm_next     dd  0
pm_next_cs  dw  0
pm_code     dw  0
pm_data     dw  0
pm_flat     dw  0
pm_table    dd  0
pm_gate     dd  0
pm_table_p  dd  0
pm_gdtr_p   dd  0
pm_gdtr     dd  0
pm_own_gdtr dd  0
pm_limit    dw  0           ; these two are a GDTR, pm_own_gdtr is their address
pm_gdt      dd  0
pm_catching dw  0
pm_block    dw  0
pm_ready    dw  0
pm_installs dw  0
pm_armed    dd  0
pm_entries  dd  0
pm_changes  dd  0
pm_renewed  dd  0
pm_count    dd  0
pm_device   dd  8 dup (0)
pm_other    dd  0
pm_writes   dd  0
pm_first    db  16 dup (0)
pm_last     db  16 dup (0)
pm_broken   dd  0
pm_length   db  0
pm_left     db  0

answer      db  0       ; 1 while the reply to a command waits to be read
            even
data_segment dw C_DATA
busy        db  0       ; 1 while scan_memory runs
            even
saved_sp    dw  0       ; stack of the program that called DOS
saved_ss    dw  0

SILENCE     equ 0100h           ; ENGINE_SILENCE in engine.h
EVENT       equ 00200000h       ; HCFG: the card has caught an access
EVENT_WRITE equ 00800000h
EVENT_PORT  equ 0F000000h       ; low bits of the port
EVENT_MPU   equ 0E0000000h      ; the device, 0 = MIDI port

ifdef DRIVER

; Selectors of the engine's own descriptor table
ENGINE_CODE equ 08h
ENGINE_DATA equ 10h
OWN_CODE    equ 18h             ; this segment
OWN_DATA    equ 20h

FAULTS      equ 20              ; exceptions of the processor

; Must match struct engine_link in catch.h
        public  _engine_link
_engine_link label byte
link_ready  dw  0               ; 1 if the engine may be called
link_both   dw  0               ; 1 if SBEINIT shall play the notes, too
link_silence dw 0               ; 1 if the next command is from end_notes
link_busy   dw  0
link_calls  dd  0
link_refused dd 0               ; calls that were not possible
link_fault  dw  0FFFFh          ; number of the exception in the engine, if there was one
link_info   dd  4 dup (0)       ; its error code or address, and what follows on the stack
link_base   dd  0               ; physical address of the engine
link_entry  dd  0
            dw  ENGINE_CODE
link_stack  dd  0
link_gdtr   dw  5 * 8 - 1
            dd  0
link_idtr   dw  FAULTS * 8 - 1
            dd  0
link_gdt    dd  5 * 2 dup (0)
link_idt    dd  FAULTS * 2 dup (0)
link_sb_last dd 0               ; pm_writes at the last access to the Sound Blaster
link_sb_pause dd 0              ; and its largest difference
link_handle dw  0               ; the block of extended memory, for the next soundfont
link_later  dw  0               ; 1 if an engine has already run
link_foreign dd 2 dup (0)       ; the voices of SBEINIT that it knew

game_flags  dd  0               ; flags of the game at the NMI
game_stack  dd  7 dup (0)

; What call_engine saves
game_gdtr   dw  0
            dd  0
game_idtr   dw  0
            dd  0
game_cr0    dd  0
game_esp    dd  0
game_ss     dw  0
game_cs     dw  0
endif

; In:  DX = port, CL = 0 for reading, AL = byte, DS = this segment, interrupts are off
; Out: AL = byte when reading, carry flag clear: we have handled the access
emm_handler proc far
ifdef DRIVER
        cmp     link_ready, 1
        je      with_engine
        stc                     ; without the engine, SBEINIT gets the access
        ret
with_engine:
endif
        push    bx
        test    cl, cl
        jz      reading
        inc     emm_writes
        cmp     dx, port_table
        jne     command
        mov     bx, emm_next
        mov     emm_bytes[bx], al
        inc     bx
        and     bx, 15
        mov     emm_next, bx
ifdef DRIVER
        push    eax
        movzx   eax, al
        call    call_engine
        pop     eax
endif
        jmp     handled
command:
ifdef DRIVER
        cmp     link_silence, 1
        jne     normal_command
        mov     link_silence, 0         ; from program_ends, not from the game
        push    eax
        mov     eax, SILENCE
        call    call_engine
        pop     eax
        jmp     handled
normal_command:
        cmp     al, 0FFh        ; reset
        jne     no_reset
        push    eax
        mov     eax, SILENCE
        call    call_engine
        pop     eax
no_reset:
endif
        mov     answer, 1
        jmp     handled
reading:
        inc     emm_reads
        cmp     dx, port_table
        jne     status
        mov     al, 0FEh        ; the reply to every command
        mov     answer, 0
        jmp     handled
status:
        mov     al, 80h         ; ready, nothing to read
        cmp     answer, 0
        je      handled
        mov     al, 0           ; ready, there is a reply to read
handled:
        pop     bx
        clc
        ret
emm_handler endp

        public  nmi_handler_
nmi_handler_ proc far
        push    ds
        push    ebx
        push    dx
        push    eax
        mov     bx, cs
        mov     ds, bx
        inc     nmi_count
        mov     dx, hcfg_port
        in      eax, dx
        mov     nmi_hcfg, eax
        test    eax, EVENT
        jz      no_event
        mov     ebx, eax
        shr     ebx, 29
        add     bx, bx
        inc     nmi_device[bx]
        test    eax, EVENT_MPU or EVENT_PORT
        jnz     nmi_done
        test    eax, EVENT_WRITE
        jz      nmi_done
        mov     bx, sp
        mov     al, ss:[bx]     ; AL of the program that was interrupted
        mov     bx, nmi_next
        mov     nmi_bytes[bx], al
        inc     bx
        and     bx, 15
        mov     nmi_next, bx
        jmp     nmi_done
no_event:
        inc     nmi_other
nmi_done:
        pop     eax
        pop     dx
        pop     ebx
        pop     ds
        jmp     cs:old_nmi
nmi_handler_ endp

        public  int21_handler_
int21_handler_ proc far
        cmp     ah, 4Ch
        je      program_ends
        cmp     ah, 31h
        je      program_ends
        cmp     ah, 0
        je      program_ends
ifdef DRIVER
        ; Another game may start while this one stays in memory.
        cmp     ah, 4Bh
        je      program_starts
endif
        jmp     dos_call
program_ends:
ifdef DRIVER
        call    end_notes
program_starts:
        mov     word ptr cs:_catch_tables, 0    ; forget the tables of old games
endif
        ; The next game can have its tables at the same places, but without our selectors.
        cmp     cs:pm_ready, 0
        je      dos_call
        push    ds
        push    bx
        push    eax
        call    disarm_switch
        mov     cs:pm_ready, 0
        pop     eax
        pop     bx
        pop     ds
        jmp     cs:old_int21
dos_call:
        inc     cs:dos_calls
        test    cs:dos_calls, 7 ; searching takes time, so not at every call
        jnz     int21_done
        cmp     cs:busy, 0
        jne     int21_done
ifdef DRIVER
        cmp     cs:link_ready, 1        ; no engine, for example while a soundfont is loaded
        jne     int21_done
endif
        mov     cs:busy, 1
        mov     cs:saved_sp, sp
        mov     cs:saved_ss, ss
        mov     ss, cs:data_segment
        mov     sp, offset C_DATA:stack_top
        push    ds
        push    es
        push    fs
        push    gs
        pushad
        mov     ds, cs:data_segment
        cld
        call    scan_memory_
        popad
        pop     gs
        pop     fs
        pop     es
        pop     ds
        mov     ss, cs:saved_ss
        mov     sp, cs:saved_sp
        mov     cs:busy, 0
int21_done:
        cli                     ; as at the start of every interrupt
        call    arm_switch
        jmp     cs:old_int21
int21_handler_ endp

ifdef DRIVER
; Stops all sounds. There is no way from real mode to the engine, so this uses the port:
; EMM386 passes the access to emm_handler.
end_notes proc near
        cmp     cs:link_ready, 1
        jne     notes_ended
        push    ax
        push    dx
        mov     cs:link_silence, 1
        mov     dx, cs:port_table[4]
        mov     al, 0FFh
        out     dx, al
        pop     dx
        pop     ax
notes_ended:
        ret
end_notes endp
endif

; Redirects the switches of the game to protected mode to pm_entry, or undoes that if the game
; uses another GDT now. Interrupts must be off. Changes only the flags.
arm_switch proc near
        cmp     cs:pm_ready, 0
        je      not_ready
        push    ds
        push    bx
        push    eax
        lds     bx, cs:pm_gdtr_p
        mov     ax, [bx]
        cmp     ax, cs:pm_limit
        jne     other_gdt
        mov     eax, [bx+2]
        cmp     eax, cs:pm_gdt
        jne     other_gdt
        lds     bx, cs:pm_table_p
        mov     eax, [bx+16]
        cmp     eax, cs:pm_next
        jne     arm_done        ; already redirected, or a switch to another place
        mov     ax, [bx+20]
        cmp     ax, cs:pm_next_cs
        jne     arm_done
        mov     dword ptr [bx+16], offset pm_entry_
        mov     ax, cs:pm_code
        mov     [bx+20], ax
        mov     eax, cs:pm_own_gdtr
        mov     [bx+4], eax
        inc     cs:pm_armed
        jmp     arm_done
other_gdt:
        call    disarm_switch
arm_done:
        pop     eax
        pop     bx
        pop     ds
not_ready:
        ret
arm_switch endp

; Undoes the redirection. Interrupts must be off. Changes EAX, BX, DS and the flags.
disarm_switch proc near
        lds     bx, cs:pm_table_p
        cmp     dword ptr [bx+16], offset pm_entry_
        jne     disarmed
        mov     ax, [bx+20]
        cmp     ax, cs:pm_code
        jne     disarmed
        mov     eax, cs:pm_next
        mov     [bx+16], eax
        mov     ax, cs:pm_next_cs
        mov     [bx+20], ax
        mov     eax, cs:pm_gdtr
        mov     [bx+4], eax
disarmed:
        ret
disarm_switch endp

; The other interrupts that extenders pass on to real mode: hardware interrupts and some
; functions of the BIOS and of drivers. Each one has a handler and the previous vector.
hook        macro number
hook_&number&:
        call    arm_switch
        jmp     cs:old_&number&
old_&number& dd 0
        endm

hook_entry  macro number
        dw      number, offset hook_&number&, offset old_&number&
        endm

        irp     number, <08h,09h,0Ah,0Bh,0Ch,0Dh,0Eh,0Fh,10h,16h,2Fh,33h,70h,71h,72h,73h>
        hook    number
        endm
        irp     number, <74h,75h,76h,77h>
        hook    number
        endm

; Table for catch_hook_interrupts() in catch.c: number, handler, place of the previous vector
        public  _catch_hooks
_catch_hooks label word
        irp     number, <08h,09h,0Ah,0Bh,0Ch,0Dh,0Eh,0Fh,10h,16h,2Fh,33h,70h,71h,72h,73h>
        hook_entry number
        endm
        irp     number, <74h,75h,76h,77h>
        hook_entry number
        endm
        dw      0

; Runs in protected mode after a switch, as 16 bit code. There is no stack yet. VCPI has
; changed EAX, ESI, and all segment registers, so only these may be used.
        public  pm_entry_
pm_entry_ proc far
        mov     ds, cs:pm_data
        mov     es, cs:pm_flat
        inc     pm_entries
        mov     esi, pm_gdtr    ; the GDT that the game wants. VCPI has loaded ours.
        mov     ax, es:[esi]
        cmp     ax, pm_limit
        jne     change_gdt
        mov     eax, es:[esi+2]
        cmp     eax, pm_gdt
        jne     change_gdt
        mov     esi, pm_gate
        mov     ax, es:[esi+4]
        test    al, al          ; only SBEINIT uses this byte
        jz      entry_done
        and     ax, 9600h
        cmp     ax, 8600h       ; present, a gate for interrupts or traps
        jne     entry_done
        mov     ax, es:[esi+2]
        cmp     ax, pm_code
        je      entry_done      ; still ours
        mov     word ptr pm_old[4], ax
        mov     ax, es:[esi]
        mov     word ptr pm_old, ax
        mov     ax, es:[esi+6]
        mov     word ptr pm_old[2], ax
        mov     word ptr es:[esi], offset pm_nmi_handler_
        mov     word ptr es:[esi+6], 0
        mov     ax, pm_code
        mov     es:[esi+2], ax
        inc     pm_renewed
entry_done:
        jmp     fword ptr cs:pm_next

; Usually at the end of the game. The next switches are normal ones, because our selectors
; and perhaps the memory of the other GDT are gone then.
change_gdt:
        inc     pm_changes
        mov     esi, pm_table
        mov     eax, pm_next
        mov     es:[esi+16], eax
        mov     ax, pm_next_cs
        mov     es:[esi+20], ax
        mov     eax, pm_gdtr
        mov     es:[esi+4], eax
        db      66h             ; all 32 bits of the address
        lgdt    fword ptr es:[eax]
        lldt    word ptr es:[esi+12]
        movzx   esi, word ptr es:[esi+14]
        test    si, si
        jz      entry_done
        add     esi, es:[eax+2]
        and     byte ptr es:[esi+5], 0FDh       ; not busy, otherwise LTR fails
        mov     esi, pm_table
        ltr     word ptr es:[esi+14]
        jmp     entry_done
pm_entry_ endp

; Runs in protected mode, as 16 bit code. The stack can be a 16 or a 32 bit one, so it is
; only used with push and pop.
        public  pm_nmi_handler_
pm_nmi_handler_ proc far
        pushfd
        push    ds
        push    eax
        push    ebx
        push    edx
        mov     ds, cs:pm_data
        movzx   ebx, al         ; the byte of the game, if it wrote one
        inc     pm_count
        mov     dx, hcfg_port
        in      eax, dx
        test    eax, EVENT
        jz      pm_no_event
        mov     edx, eax
        shr     edx, 29
        inc     pm_device[edx*4]
ifdef DRIVER
        cmp     edx, 2
        jne     no_sound_blaster
        mov     edx, pm_writes
        xchg    edx, link_sb_last
        neg     edx
        add     edx, link_sb_last
        cmp     edx, link_sb_pause
        jbe     no_sound_blaster
        mov     link_sb_pause, edx
no_sound_blaster:
endif
        test    eax, EVENT_MPU or EVENT_PORT
ifdef DRIVER
        jnz     pm_no_data
else
        jnz     pm_done
endif
        test    eax, EVENT_WRITE
        jz      pm_done
        mov     edx, pm_writes
        inc     pm_writes
        cmp     edx, 16
        jae     pm_store_last
        mov     pm_first[edx], bl
pm_store_last:
        and     edx, 15
        mov     pm_last[edx], bl

        ; Is every message complete?
        cmp     bl, 0F8h
        jae     pm_checked      ; may be anywhere, even inside of messages
        cmp     bl, 80h
        jae     pm_status
        cmp     pm_left, 0
        jne     pm_data_byte
        mov     al, pm_length   ; the same status again
        mov     pm_left, al
pm_data_byte:
        sub     pm_left, 1
        adc     pm_left, 0      ; stays 0 if the length isn't known
        jmp     pm_checked
pm_status:
        cmp     pm_left, 0
        je      pm_new_message
        inc     pm_broken
pm_new_message:
        mov     al, 0           ; F0 to F7: any length
        cmp     bl, 0F0h
        jae     pm_set_length
        mov     al, 2
        cmp     bl, 0C0h
        jb      pm_set_length
        cmp     bl, 0E0h
        jae     pm_set_length
        mov     al, 1           ; C0 to DF: program and channel pressure
pm_set_length:
        mov     pm_length, al
        mov     pm_left, al
        jmp     pm_checked
pm_checked:
ifdef DRIVER
        mov     eax, ebx
        call    call_engine
        cmp     link_ready, 1
        jne     pm_done
        cmp     link_both, 0
        jne     pm_done

        ; SBEINIT must handle the access, but shall not play the note, too. So it gets FE,
        ; which means that the cable is still connected. Then the game goes on. SBEINIT must
        ; also see whether the game has allowed interrupts, so it gets the flags of the game.
        ; They are behind our registers, EIP and CS.
        irp     place, <0,4,8>          ; EDX, EBX, EAX
        pop     game_stack[place]
        endm
        pop     word ptr game_stack[12] ; DS
        irp     place, <14,18,22>       ; our flags, EIP, CS
        pop     game_stack[place]
        endm
        pop     game_flags
        push    game_flags
        irp     place, <22,18,14>
        push    game_stack[place]
        endm
        push    word ptr game_stack[12]
        irp     place, <8,4,0>
        push    game_stack[place]
        endm
        and     game_flags, not 00024100h   ; no single steps, V86 mode, or nested task
        pop     edx
        pop     ebx
        pop     eax
        pop     ds
        popfd
        push    eax
        mov     al, 0FEh
        push    cs:game_flags
        db      66h
        push    cs
        db      66h, 68h        ; PUSH of 32 bits
        dd      offset muted
        jmp     fword ptr cs:pm_old
        db      0EEh            ; OUT DX, AL. SBEINIT may look at the instruction before.
muted:
        pop     eax
        iretd

pm_no_data:
        and     eax, EVENT_MPU or EVENT_PORT or EVENT_WRITE
        cmp     eax, 01000000h or EVENT_WRITE
        jne     pm_done
        cmp     bl, 0FFh        ; reset
        jne     pm_done
        mov     eax, SILENCE
        call    call_engine
endif
        jmp     pm_done
pm_no_event:
        inc     pm_other
pm_done:
        pop     edx
        pop     ebx
        pop     eax
        pop     ds
        popfd
        jmp     fword ptr cs:pm_old
pm_nmi_handler_ endp

ifdef DRIVER

; Calls the engine. It lies in extended memory, which the page tables of the game may not
; contain. So paging is off while it runs, and all addresses are physical ones. This part
; is in conventional memory, where both are the same (install_handler in pmscan.c checks it).
;
; In: EAX = event, DS = this segment as data, protected mode, interrupts and NMI are off
; Changes only EAX and the flags.
call_engine proc near
        cmp     link_ready, 1
        jne     refused
        cmp     link_busy, 0
        jne     refused
        push    ebx
        mov     bx, cs
        test    bl, 3           ; only possible with all privileges
        pop     ebx
        jnz     refused
        mov     link_busy, 1
        inc     link_calls
        pushad
        push    ds
        push    es
        push    fs
        push    gs
        mov     game_cs, cs
        mov     game_ss, ss
        mov     game_esp, esp
        db      66h             ; all 32 bits of the address
        sgdt    fword ptr game_gdtr
        db      66h
        sidt    fword ptr game_idtr
        mov     ebx, cr0
        mov     game_cr0, ebx
        and     ebx, 7FFFFFFFh
        mov     cr0, ebx
        jmp     short paging_off
paging_off:
        db      66h
        lgdt    fword ptr link_gdtr
        db      66h
        lidt    fword ptr link_idtr
        db      0EAh            ; JMP OWN_CODE:own_segments
        dw      offset own_segments, OWN_CODE
own_segments:
        mov     bx, ENGINE_DATA
        mov     ss, bx
        mov     esp, cs:link_stack
        mov     ds, bx
        mov     es, bx
        cld
        call    fword ptr cs:link_entry
leave_engine:
        mov     bx, OWN_DATA
        mov     ds, bx
        mov     ebx, game_cr0
        mov     cr0, ebx
        jmp     short paging_on
paging_on:
        db      66h
        lgdt    fword ptr game_gdtr
        db      66h
        lidt    fword ptr game_idtr
        lss     esp, fword ptr game_esp
        push    game_cs
        push    offset game_segments
        retf
game_segments:
        pop     gs
        pop     fs
        pop     es
        pop     ds
        popad
        mov     link_busy, 0
        ret
refused:
        inc     link_refused
        ret
call_engine endp

; The engine has caused an exception. It is never called again, and SBEINIT plays the music.
fault_macro macro number
fault_&number&:
        push    number
        jmp     fault
        endm
        irp     number, <0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19>
        fault_macro number
        endm
fault:
        mov     bx, OWN_DATA
        mov     ds, bx
        pop     link_fault
        pop     link_info
        pop     link_info[4]
        pop     link_info[8]
        pop     link_info[12]
        mov     link_ready, 0
        jmp     leave_engine

; Table for prepare_engine() in a2midi.c
        public  _engine_faults
_engine_faults label word
        irp     number, <0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19>
        dw      offset fault_&number&
        endm
endif

; int __far install_trap(void)
; Asks EMM386 to call emm_handler for both ports. Returns 1 if it worked, otherwise 0.
        public  install_trap_
install_trap_ proc far
        push    ds
        push    es
        push    ebx
        push    ecx
        push    edx
        push    si
        push    di
        push    bp
        mov     ax, cs
        mov     ds, ax
        mov     dx, port_table[4]
        shl     edx, 16
        mov     dx, port_table
        mov     cx, 2
        mov     si, offset port_table
        mov     di, offset resident_end
        mov     ax, 4A15h
        mov     bx, 0
        stc
        int     2Fh
        mov     ax, 0
        jc      not_installed
        inc     ax
not_installed:
        pop     bp
        pop     di
        pop     si
        pop     edx
        pop     ecx
        pop     ebx
        pop     es
        pop     ds
        ret
install_trap_ endp

resident_end label byte

RESIDENT ends
        end
