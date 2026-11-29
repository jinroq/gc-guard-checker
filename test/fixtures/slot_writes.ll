; Writes to the slot of v by calls, asm and holders, and uses of the address
; of the slot not followed. In each function, a pointer into v is taken, and
; the GC call rb_ary_new follows, before the read through the pointer.
@.str = private constant [2 x i8] c"x\00"
@g_ptr = global ptr null

declare i64 @rb_str_new_cstr(ptr)
declare i64 @rb_ary_new()
declare void @may_overwrite(ptr)
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)

; v is stored to a slot with a volatile store, and the address of the slot is
; stored to a global, through which it may be overwritten unseen. Reported.
define i8 @bad_volatile_slot_address_to_global() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store volatile i64 %v, ptr %s
  store ptr %s, ptr @g_ptr
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same without the address stored anywhere. Not reported.
define i8 @ok_volatile_slot() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store volatile i64 %v, ptr %s
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The slot is a memory output of an asm before the GC call, and is guarded
; after it. Reported.
define i8 @bad_slot_overwritten_by_asm_then_guarded() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  call void asm sideeffect "", "=*m"(ptr elementtype(i64) %s)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  ret i8 %ch
}

; The same with a call receiving the address of the slot (as
; rb_string_value(&v)), not the GC call. Reported.
define i8 @bad_slot_overwritten_by_call_then_guarded() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr @g_ptr, i64 8, i1 false)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  ret i8 %ch
}

; The slot is only guarded after the GC call. Not reported.
define i8 @ok_slot_guarded_after_gc_call() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  ret i8 %ch
}

; The call receiving the address of the slot is the GC call, which stores
; there when it returns, after GC, and the slot is guarded after. Not reported
; (boundary).
define i8 @ok_slot_written_by_gc_call_itself() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  call void @may_overwrite(ptr %s)
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  ret i8 %ch
}

; The address of the slot is stored through pp, which holds the address of
; the pointer variable h only, so h holds it. Nothing stores over v. Not
; reported.
define i8 @ok_address_stored_through_holder_pointer() {
entry:
  %s = alloca i64
  %h = alloca ptr
  %pp = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %h, ptr %pp
  %q = load ptr, ptr %pp
  store ptr %s, ptr %q
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same, and a pointer read from h stores over v. Reported.
define i8 @bad_address_stored_through_holder_pointer() {
entry:
  %s = alloca i64
  %h = alloca ptr
  %pp = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %h, ptr %pp
  %q = load ptr, ptr %pp
  store ptr %s, ptr %q
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %p = load ptr, ptr %h
  store i64 0, ptr %p
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot is copied by memcpy to another field of a struct,
; and a pointer read from there stores over v. Reported.
define i8 @bad_memcpy_in_holder() {
entry:
  %s = alloca i64
  %h = alloca [2 x ptr]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %s, ptr %h
  %hb = getelementptr i8, ptr %h, i64 8
  call void @llvm.memcpy.p0.p0.i64(ptr %hb, ptr %h, i64 8, i1 false)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %p = load ptr, ptr %hb
  store i64 0, ptr %p
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same without the store: the memcpy does not store over v. Not
; reported.
define i8 @ok_memcpy_in_holder() {
entry:
  %s = alloca i64
  %h = alloca [2 x ptr]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %s, ptr %h
  %hb = getelementptr i8, ptr %h, i64 8
  call void @llvm.memcpy.p0.p0.i64(ptr %hb, ptr %h, i64 8, i1 false)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %p = load volatile ptr, ptr %hb
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The slot is a memory input of an asm clobbering memory, which may store
; there. Reported.
define i8 @bad_slot_to_asm_with_memory_clobber() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  call void asm sideeffect "", "*m,~{memory}"(ptr elementtype(i64) %s)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The slot is the memory output of an asm with an output and an input.
; Reported.
define i8 @bad_asm_output_slot_and_input_other() {
entry:
  %s = alloca i64
  %other = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  call void asm sideeffect "", "=*m,*m"(ptr elementtype(i64) %s, ptr elementtype(i64) %other)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The slot is the memory input of the same asm. Not reported (boundary).
define i8 @ok_asm_output_other_and_input_slot() {
entry:
  %s = alloca i64
  %other = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  call void asm sideeffect "", "=*m,*m"(ptr elementtype(i64) %other, ptr elementtype(i64) %s)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The slot is the memory input of an asm with a direct output (its result),
; which is not an argument. Not reported.
define i8 @ok_asm_direct_output_and_input_slot() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %r = call i64 asm sideeffect "", "=r,*m"(ptr elementtype(i64) %s)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot is stored to memory an argument points to, through
; which it may be overwritten unseen. Reported.
define i8 @bad_slot_address_stored_to_argument(ptr %out) {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %s, ptr %out
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot is stored to a pointer variable by a cmpxchg, a use
; not followed, so the slot is not taken to hold v. Reported.
define i8 @bad_slot_address_through_cmpxchg() {
entry:
  %s = alloca i64
  %h = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %x = cmpxchg ptr %h, ptr null, ptr %s seq_cst seq_cst
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot is only compared, which stores nothing. Not
; reported.
define i8 @ok_slot_address_compared() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %c = icmp eq ptr %s, null
  call void asm sideeffect "", "r"(i1 %c)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot as an integer is masked and compared (an alignment
; check), which stores nothing. Not reported.
define i8 @ok_slot_address_integer_masked() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %i = ptrtoint ptr %s to i64
  %m = and i64 %i, 7
  %c = icmp eq i64 %m, 0
  call void asm sideeffect "", "r"(i1 %c)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot as an integer is put in an aggregate, a use not
; followed, so the slot is not taken to hold v. Reported.
define i8 @bad_slot_address_integer_in_aggregate(ptr %out) {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %i = ptrtoint ptr %s to i64
  %agg = insertvalue { i64, i64 } poison, i64 %i, 0
  store { i64, i64 } %agg, ptr %out
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; In a loop, the GC call receiving the address of the slot stores there when
; it returns, so in the next iteration, GC happens with v out of the slot,
; which is guarded after the loop. Reported.
define i8 @bad_slot_written_by_gc_call_in_loop(i64 %n) {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  br label %loop

loop:
  %i = phi i64 [ 0, %entry ], [ %i.next, %loop ]
  call void @may_overwrite(ptr %s)
  %ch = load i8, ptr %ptr
  %i.next = add i64 %i, 1
  %done = icmp slt i64 %i.next, %n
  br i1 %done, label %loop, label %exit

exit:
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  ret i8 %ch
}
