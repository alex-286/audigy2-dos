; Start of the engine of A2MIDI, see engine.h. It is linked as a plain memory image.
;
; Copyright (c) 2026 Alexander Schmidt
; SPDX-License-Identifier: MIT

.386p

; The order of the segments in memory. The stack must be the last one.
_TEXT   segment para public use32 'CODE'
_TEXT   ends
CONST   segment dword public use32 'DATA'
CONST   ends
CONST2  segment dword public use32 'DATA'
CONST2  ends
_DATA   segment dword public use32 'DATA'
_DATA   ends
_BSS    segment dword public use32 'BSS'
_BSS    ends
STACK   segment para public use32 'STACK'
        db      2000h dup (?)
stack_top label byte
STACK   ends
DGROUP  group   CONST, CONST2, _DATA, _BSS, STACK

        extrn   engine_event_:near

_TEXT   segment
        assume  cs:_TEXT, ds:DGROUP

; Must match struct engine_header in engine.h, and must be at offset 0
        public  _engine_header
_engine_header label byte
        db      'A2ENGIN1'
        dd      offset entry
        dd      offset DGROUP:stack_top
        db      100 dup (0)

; In: EAX = MIDI byte or another event. All segments are flat, the direction flag is clear.
entry   proc    far
        call    engine_event_
        ret
entry   endp

_TEXT   ends
        end
