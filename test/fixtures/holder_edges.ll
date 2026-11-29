; Holders of the address of the slot of v: fields of a struct, chains of
; pointer variables, allocas chosen by a select, and asm. In each function,
; the slot escapes (to an asm as a memory input, as by RB_GC_GUARD) and holds
; v, a pointer into v is taken, and the GC call rb_ary_new follows, before the
; read through the pointer.
@.str = private constant [2 x i8] c"x\00"

declare i64 @rb_str_new_cstr(ptr)
declare i64 @rb_ary_new()

; The address of the slot is in the field at 8 of a struct, and the store is
; through a pointer read from the field at 0, which is not the slot. Not
; reported.
define i8 @ok_struct_other_field(ptr %w) {
entry:
  %s = alloca i64
  %args = alloca [2 x ptr]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %w, ptr %args
  %field = getelementptr i8, ptr %args, i64 8
  store ptr %s, ptr %field
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %p0 = load ptr, ptr %args
  store i64 0, ptr %p0
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same, but the pointer is read from the field at 8, the slot. Reported
; (boundary).
define i8 @bad_struct_same_field(ptr %w) {
entry:
  %s = alloca i64
  %args = alloca [2 x ptr]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %w, ptr %args
  %field = getelementptr i8, ptr %args, i64 8
  store ptr %s, ptr %field
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %field2 = getelementptr i8, ptr %args, i64 8
  %p8 = load ptr, ptr %field2
  store i64 0, ptr %p8
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; Four levels of holders (the limit), read down to the slot to store over v.
; Reported.
define i8 @bad_holders_at_limit() {
entry:
  %s = alloca i64
  %h1 = alloca ptr
  %h2 = alloca ptr
  %h3 = alloca ptr
  %h4 = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %s, ptr %h1
  store ptr %h1, ptr %h2
  store ptr %h2, ptr %h3
  store ptr %h3, ptr %h4
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %l4 = load ptr, ptr %h4
  %l3 = load ptr, ptr %l4
  %l2 = load ptr, ptr %l3
  %l1 = load ptr, ptr %l2
  store i64 0, ptr %l1
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; Five levels, over the limit: the slot is not taken to hold v. Reported.
define i8 @bad_holders_over_limit() {
entry:
  %s = alloca i64
  %h1 = alloca ptr
  %h2 = alloca ptr
  %h3 = alloca ptr
  %h4 = alloca ptr
  %h5 = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %s, ptr %h1
  store ptr %h1, ptr %h2
  store ptr %h2, ptr %h3
  store ptr %h3, ptr %h4
  store ptr %h4, ptr %h5
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %l5 = load ptr, ptr %h5
  %l4 = load ptr, ptr %l5
  %l3 = load ptr, ptr %l4
  %l2 = load ptr, ptr %l3
  %l1 = load ptr, ptr %l2
  store i64 0, ptr %l1
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; Four levels, and a fifth holder that is stored but never used: it does not
; make the slot unknown. Reported, confirmed on one path.
define i8 @bad_holders_with_unused_deeper() {
entry:
  %s = alloca i64
  %h5 = alloca ptr
  %h1 = alloca ptr
  %h2 = alloca ptr
  %h3 = alloca ptr
  %h4 = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %s, ptr %h1
  store ptr %h1, ptr %h2
  store ptr %h2, ptr %h3
  store ptr %h3, ptr %h4
  store ptr %h4, ptr %h5
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %l4 = load ptr, ptr %h4
  %l3 = load ptr, ptr %l4
  %l2 = load ptr, ptr %l3
  %l1 = load ptr, ptr %l2
  store i64 0, ptr %l1
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; A pointer variable holding the address of the slot is a memory input of an
; asm (as by RB_GC_GUARD), which does not store there. Not reported.
define i8 @ok_holder_to_asm_input() {
entry:
  %s = alloca i64
  %holder = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  store ptr %s, ptr %holder
  call void asm sideeffect "", "*m"(ptr elementtype(ptr) %holder)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %h = load ptr, ptr %holder
  ret i8 %ch
}

; The variable is a memory output of an asm, which may store another address
; there, so v stored through it may not be in the slot. Reported.
define i8 @bad_holder_to_asm_output() {
entry:
  %s = alloca i64
  %holder = alloca ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %s, ptr %holder
  call void asm sideeffect "", "=*m"(ptr elementtype(ptr) %holder)
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %p = load ptr, ptr %holder
  store i64 %v, ptr %p
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The slot itself is a memory output of an asm, which stores over v.
; Reported.
define i8 @bad_slot_to_asm_output() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  call void asm sideeffect "", "=*m"(ptr elementtype(i64) %s)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot is stored to one of two pointer variables chosen by
; a select, and read back from it to store over v. Reported.
define i8 @bad_holder_chosen_by_select(i1 %c) {
entry:
  %s = alloca i64
  %h1 = alloca ptr
  %h2 = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %h = select i1 %c, ptr %h1, ptr %h2
  store ptr %s, ptr %h
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %p = load ptr, ptr %h1
  store i64 0, ptr %p
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; Four levels of holders, and a fifth holder stored the fourth but never used,
; while v stays in the slot: the fifth does not make the slot unknown. Not
; reported.
define i8 @ok_holders_with_unused_deeper() {
entry:
  %s = alloca i64
  %h5 = alloca ptr
  %h1 = alloca ptr
  %h2 = alloca ptr
  %h3 = alloca ptr
  %h4 = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %s, ptr %h1
  store ptr %h1, ptr %h2
  store ptr %h2, ptr %h3
  store ptr %h3, ptr %h4
  store ptr %h4, ptr %h5
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same, but the fifth holder is read, so the slot may be stored through
; it unseen, and is not taken to hold v. Reported (boundary).
define i8 @bad_holders_with_used_deeper() {
entry:
  %s = alloca i64
  %h5 = alloca ptr
  %h1 = alloca ptr
  %h2 = alloca ptr
  %h3 = alloca ptr
  %h4 = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %s, ptr %h1
  store ptr %h1, ptr %h2
  store ptr %h2, ptr %h3
  store ptr %h3, ptr %h4
  store ptr %h4, ptr %h5
  %l5 = load volatile ptr, ptr %h5
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot is stored to one of two pointer variables chosen by
; a select, but nothing stores through them, and v stays in the slot. Not
; reported.
define i8 @ok_holder_chosen_by_select(i1 %c) {
entry:
  %s = alloca i64
  %h1 = alloca ptr
  %h2 = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %h = select i1 %c, ptr %h1, ptr %h2
  store ptr %s, ptr %h
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %p = load volatile ptr, ptr %h1
  ret i8 %ch
}

; The address of the slot is stored at 0 and, through another address of the
; slot, at 8 of a struct (both through GEPs, so that the struct is found the
; same way twice), and a pointer read from 8 stores over v. Whichever address
; is followed first, the offset 8 may be found after the loads from the struct
; are checked. Reported.
define i8 @bad_holder_offset_found_late() {
entry:
  %s = alloca i64
  %args = alloca [2 x ptr]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %f0 = getelementptr i8, ptr %args, i64 0
  store ptr %s, ptr %f0
  %s2 = getelementptr i8, ptr %s, i64 0
  %f8 = getelementptr i8, ptr %args, i64 8
  store ptr %s2, ptr %f8
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %g8 = getelementptr i8, ptr %args, i64 8
  %p = load ptr, ptr %g8
  store i64 0, ptr %p
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

define i8 @bad_holder_offset_found_late_reversed() {
entry:
  %s = alloca i64
  %args = alloca [2 x ptr]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %s2 = getelementptr i8, ptr %s, i64 0
  %f8 = getelementptr i8, ptr %args, i64 8
  store ptr %s2, ptr %f8
  %f0 = getelementptr i8, ptr %args, i64 0
  store ptr %s, ptr %f0
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %g8 = getelementptr i8, ptr %args, i64 8
  %p = load ptr, ptr %g8
  store i64 0, ptr %p
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}
