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

; The same with a memcpy over the slot, not the GC call. Reported.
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

declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
declare ptr @rb_gc_guarded_ptr_val(ptr, i64)
declare ptr @rb_gc_guarded_ptr(ptr)
@g_buf = global [2 x ptr] zeroinitializer

; The address of the slot is converted to an integer and back, and a store
; through it is at 8, past v. Not reported.
define i8 @ok_integer_round_trip_past_value() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %i = ptrtoint ptr %s to i64
  %p = inttoptr i64 %i to ptr
  %q = getelementptr i8, ptr %p, i64 8
  store i64 0, ptr %q
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same, but the store is at 0, over v. Reported (boundary).
define i8 @bad_integer_round_trip_to_value() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %i = ptrtoint ptr %s to i64
  %p = inttoptr i64 %i to ptr
  store i64 0, ptr %p
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot as an integer is advanced in a loop and only
; compared. Not reported.
define i8 @ok_integer_address_advanced_in_loop(i64 %end) {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %start = ptrtoint ptr %s to i64
  br label %loop

loop:
  %a = phi i64 [ %start, %entry ], [ %a.next, %loop ]
  %a.next = add i64 %a, 8
  %done = icmp ult i64 %a.next, %end
  br i1 %done, label %loop, label %exit

exit:
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same, with a store through each address, the first over v. Reported.
define i8 @bad_integer_address_advanced_in_loop_to_store(i64 %end) {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %start = ptrtoint ptr %s to i64
  br label %loop

loop:
  %a = phi i64 [ %start, %entry ], [ %a.next, %loop ]
  %ap = inttoptr i64 %a to ptr
  store i64 0, ptr %ap
  %a.next = add i64 %a, 8
  %done = icmp ult i64 %a.next, %end
  br i1 %done, label %loop, label %exit

exit:
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot is frozen and only compared. Not reported.
define i8 @ok_slot_address_frozen() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %fz = freeze ptr %s
  %c = icmp eq ptr %fz, null
  call void asm sideeffect "", "r"(i1 %c)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; A store over v through the frozen address. Reported.
define i8 @bad_store_through_frozen_address() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %fz = freeze ptr %s
  store i64 0, ptr %fz
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot, as an integer, is returned, which stores nothing.
; Not reported.
define i64 @ok_slot_address_returned_as_integer() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %i = ptrtoint ptr %s to i64
  %r = add i64 %i, 0
  ret i64 %r
}

; The same as a pointer. Not reported.
define ptr @ok_slot_address_returned() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret ptr %s
}

; rb_gc_guarded_ptr_val, RB_GC_GUARD without asm, receives the address of the
; slot and does not store there. Not reported.
define i8 @ok_guarded_ptr_val_before_gc_call() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %g = call ptr @rb_gc_guarded_ptr_val(ptr %s, i64 %v)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; RB_GC_GUARD(v) = other without asm: rb_gc_guarded_ptr_val returns the
; address of the slot, and other is stored through it over v before the GC
; call. Reported.
define i8 @bad_stored_through_guarded_ptr_val() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %g = call ptr @rb_gc_guarded_ptr_val(ptr %s, i64 %v)
  store volatile i64 8, ptr %g
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same through rb_gc_guarded_ptr (RB_GC_GUARD of MSVC). Reported.
define i8 @bad_stored_through_guarded_ptr() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %g = call ptr @rb_gc_guarded_ptr(ptr %s)
  store volatile i64 8, ptr %g
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; v itself is stored again through the returned address, as
; RB_GC_GUARD(v) = v. Not reported.
define i8 @ok_value_stored_through_guarded_ptr_val() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %g = call ptr @rb_gc_guarded_ptr_val(ptr %s, i64 %v)
  store volatile i64 %v, ptr %g
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; A function not known receives the address of the slot, as
; rb_string_value(&v), and may store over v before the GC call. Reported.
define i8 @bad_slot_overwritten_by_external_call() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  call void @may_overwrite(ptr %s)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot as an integer goes through 7 additions (the limit
; is 8) and is compared. Not reported.
define i8 @ok_integer_arithmetic_7() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %i0 = ptrtoint ptr %s to i64
  %i1 = add i64 %i0, 1
  %i2 = add i64 %i1, 1
  %i3 = add i64 %i2, 1
  %i4 = add i64 %i3, 1
  %i5 = add i64 %i4, 1
  %i6 = add i64 %i5, 1
  %i7 = add i64 %i6, 1
  %c = icmp eq i64 %i7, 0
  call void asm sideeffect "", "r"(i1 %c)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot as an integer goes through 8 additions (the limit
; is 8) and is compared. Not reported (boundary).
define i8 @ok_integer_arithmetic_8() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %i0 = ptrtoint ptr %s to i64
  %i1 = add i64 %i0, 1
  %i2 = add i64 %i1, 1
  %i3 = add i64 %i2, 1
  %i4 = add i64 %i3, 1
  %i5 = add i64 %i4, 1
  %i6 = add i64 %i5, 1
  %i7 = add i64 %i6, 1
  %i8 = add i64 %i7, 1
  %c = icmp eq i64 %i8, 0
  call void asm sideeffect "", "r"(i1 %c)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; Through 9 additions, over the limit, it is not followed, and the slot is
; not taken to hold v. Reported (boundary).
define i8 @bad_integer_arithmetic_9() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %i0 = ptrtoint ptr %s to i64
  %i1 = add i64 %i0, 1
  %i2 = add i64 %i1, 1
  %i3 = add i64 %i2, 1
  %i4 = add i64 %i3, 1
  %i5 = add i64 %i4, 1
  %i6 = add i64 %i5, 1
  %i7 = add i64 %i6, 1
  %i8 = add i64 %i7, 1
  %i9 = add i64 %i8, 1
  %c = icmp eq i64 %i9, 0
  call void asm sideeffect "", "r"(i1 %c)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot is in a struct, whose other field is cleared by a
; memset, which does not store over v. Not reported.
define i8 @ok_memset_holder() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %h = alloca [2 x ptr]
  store ptr %s, ptr %h
  %h8 = getelementptr i8, ptr %h, i64 8
  call void @llvm.memset.p0.i64(ptr %h8, i8 0, i64 8, i1 false)
  %l = load volatile ptr, ptr %h
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The struct holding the address of the slot is copied to a global, through
; which v may be overwritten unseen. Reported.
define i8 @bad_holder_copied_to_global() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %h = alloca [2 x ptr]
  store ptr %s, ptr %h
  call void @llvm.memcpy.p0.p0.i64(ptr @g_buf, ptr %h, i64 16, i1 false)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot or of the word after it, merged by a phi, goes
; through ptrtoint and freeze back to a pointer, through which 0 is stored.
; On the path with the slot itself, v is overwritten. Reported, whichever
; offset reaches the integer first.
define i8 @bad_merged_offsets_through_frozen_integer(i1 %c) {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %s8 = getelementptr i8, ptr %s, i64 8
  br i1 %c, label %then, label %join
then:
  br label %join
join:
  %p = phi ptr [ %s8, %entry ], [ %s, %then ]
  %i = ptrtoint ptr %p to i64
  %fz = freeze i64 %i
  %q = inttoptr i64 %fz to ptr
  store i64 0, ptr %q
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same with the address of the slot itself reaching the phi later than
; the other, through a longer chain of GEPs
define i8 @bad_merged_offsets_through_frozen_integer_2(i1 %c) {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %s8 = getelementptr i8, ptr %s, i64 8
  %s0a = getelementptr i8, ptr %s, i64 0
  %s0 = getelementptr i8, ptr %s0a, i64 0
  br i1 %c, label %then, label %join
then:
  br label %join
join:
  %p = phi ptr [ %s8, %entry ], [ %s0, %then ]
  %i = ptrtoint ptr %p to i64
  %fz = freeze i64 %i
  %q = inttoptr i64 %fz to ptr
  store i64 0, ptr %q
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; Only the word after the slot is stored to that way. Not reported (boundary).
define i8 @ok_offset_through_frozen_integer() {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %s8 = getelementptr i8, ptr %s, i64 8
  %i = ptrtoint ptr %s8 to i64
  %fz = freeze i64 %i
  %q = inttoptr i64 %fz to ptr
  store i64 0, ptr %q
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot as an integer reaches a phi both after 8
; operations and directly, and the phi is only compared. Reached directly,
; within the limit, it is followed, whatever the order of the paths. Not
; reported.
define i8 @ok_integer_reached_by_long_and_short_paths(i1 %c0) {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %i0 = ptrtoint ptr %s to i64
  br i1 %c0, label %long, label %short
long:
  %l1 = add i64 %i0, 1
  %l2 = add i64 %l1, 1
  %l3 = add i64 %l2, 1
  %l4 = add i64 %l3, 1
  %l5 = add i64 %l4, 1
  %l6 = add i64 %l5, 1
  %l7 = add i64 %l6, 1
  %l8 = add i64 %l7, 1
  br label %join
short:
  br label %join
join:
  %p = phi i64 [ %l8, %long ], [ %i0, %short ]
  %c = icmp eq i64 %p, 0
  call void asm sideeffect "", "r"(i1 %c)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same with the incoming values of the phi in the other order
define i8 @ok_integer_reached_by_long_and_short_paths_2(i1 %c0) {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %i0 = ptrtoint ptr %s to i64
  br i1 %c0, label %long, label %short
long:
  %l1 = add i64 %i0, 1
  %l2 = add i64 %l1, 1
  %l3 = add i64 %l2, 1
  %l4 = add i64 %l3, 1
  %l5 = add i64 %l4, 1
  %l6 = add i64 %l5, 1
  %l7 = add i64 %l6, 1
  %l8 = add i64 %l7, 1
  br label %join
short:
  br label %join
join:
  %p = phi i64 [ %i0, %short ], [ %l8, %long ]
  %c = icmp eq i64 %p, 0
  call void asm sideeffect "", "r"(i1 %c)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same with 0 stored through the phi converted back, over v. Reported.
define i8 @bad_integer_reached_by_long_and_short_paths_to_store(i1 %c0) {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %i0 = ptrtoint ptr %s to i64
  br i1 %c0, label %long, label %short
long:
  %l1 = add i64 %i0, 1
  %l2 = add i64 %l1, 1
  %l3 = add i64 %l2, 1
  %l4 = add i64 %l3, 1
  %l5 = add i64 %l4, 1
  %l6 = add i64 %l5, 1
  %l7 = add i64 %l6, 1
  %l8 = add i64 %l7, 1
  br label %join
short:
  br label %join
join:
  %p = phi i64 [ %l8, %long ], [ %i0, %short ]
  %q = inttoptr i64 %p to ptr
  store i64 0, ptr %q
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot as an integer reaches a phi after 4 operations and
; directly, and 5 more operations follow the phi before it is compared. The
; block of the longer path is placed after the phi, so that it is followed
; first, beyond the limit after the phi. Followed again from the phi when
; reached directly, within the limit. Not reported.
define i8 @ok_integer_reached_again_by_shorter_path(i1 %c0) {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %i0 = ptrtoint ptr %s to i64
  br i1 %c0, label %long, label %short
short:
  br label %join
join:
  %p = phi i64 [ %l4, %long ], [ %i0, %short ]
  %m1 = add i64 %p, 1
  %m2 = add i64 %m1, 1
  %m3 = add i64 %m2, 1
  %m4 = add i64 %m3, 1
  %m5 = add i64 %m4, 1
  %c = icmp eq i64 %m5, 0
  call void asm sideeffect "", "r"(i1 %c)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
long:
  %l1 = add i64 %i0, 1
  %l2 = add i64 %l1, 1
  %l3 = add i64 %l2, 1
  %l4 = add i64 %l3, 1
  br label %join
}

; As realpath_rec in CRuby with the two stores to the slot merged into one of
; a phi: the slot holds Qnil (4) on the path through %other, where nothing
; keeps v at the GC call, while the slot is guarded after. Reported.
define i8 @bad_phi_with_constant_stored_then_guarded(i1 %c) {
entry:
  %s = alloca i64
  store i64 4, ptr %s
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  br i1 %c, label %copy, label %other
copy:
  br label %join
other:
  br label %join
join:
  %o = phi i64 [ %v, %copy ], [ 4, %other ]
  store i64 %o, ptr %s
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  ret i8 %ch
}

; The same with v on both paths. Not reported (boundary).
define i8 @ok_phi_without_constant_stored_then_guarded(i1 %c) {
entry:
  %s = alloca i64
  store i64 4, ptr %s
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  br i1 %c, label %copy, label %other
copy:
  br label %join
other:
  br label %join
join:
  %o = phi i64 [ %v, %copy ], [ %v, %other ]
  store i64 %o, ptr %s
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  ret i8 %ch
}

; v is loaded from the slot, which holds it from before v is defined, with no
; store of v after. The slot is guarded after the GC call. Not reported
; (boundary).
define i8 @ok_value_loaded_from_guarded_slot() {
entry:
  %s = alloca i64
  %n = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %n, ptr %s
  %v = load i64, ptr %s
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  ret i8 %ch
}

; v is stored to the slot (set to Qnil before v) on each of two paths, so the
; slot holds v at the GC call, and is guarded after. Not reported (boundary).
define i8 @ok_value_stored_on_both_paths_then_guarded(i1 %c) {
entry:
  %s = alloca i64
  store i64 4, ptr %s
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  br i1 %c, label %one, label %two
one:
  store i64 %v, ptr %s
  br label %join
two:
  store i64 %v, ptr %s
  br label %join
join:
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  ret i8 %ch
}

; The same with v stored on one path only. Reported.
define i8 @bad_value_stored_on_one_path_then_guarded(i1 %c) {
entry:
  %s = alloca i64
  store i64 4, ptr %s
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  br i1 %c, label %one, label %two
one:
  store i64 %v, ptr %s
  br label %join
two:
  br label %join
join:
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  ret i8 %ch
}

; In a loop, v is stored to the slot on each of two paths after it is made,
; and the slot is guarded after the GC call. The slot holds v at the call.
; Not reported (boundary).
define i8 @ok_value_stored_on_both_paths_in_loop(i1 %c, i64 %n) {
entry:
  %s = alloca i64
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %join ]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  br i1 %c, label %one, label %two
one:
  store i64 %v, ptr %s
  br label %join
two:
  store i64 %v, ptr %s
  br label %join
join:
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i8 %ch
}

; As ok_value_replaced_in_loop_then_guarded in path_sensitive_slots.c, with
; the new value stored on each of two paths, which meet in a block before the
; phi. Each value the phi takes is in the slot at the end of its incoming
; block. Not reported (boundary).
declare i64 @rb_obj_as_string(i64)

define i8 @ok_phi_of_values_stored_on_both_paths_in_loop(ptr %argv, i1 %c, i1 %d, i64 %n) {
entry:
  %s = alloca i64
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %join ]
  %a = load i64, ptr %argv
  store i64 %a, ptr %s
  br i1 %c, label %conv, label %join
conv:
  %b = call i64 @rb_obj_as_string(i64 %a)
  br i1 %d, label %one, label %two
one:
  store i64 %b, ptr %s
  br label %mid
two:
  store i64 %b, ptr %s
  br label %mid
mid:
  br label %join
join:
  %v = phi i64 [ %a, %loop ], [ %b, %mid ]
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i8 %ch
}

; The same with the new value stored on one of the paths only. Reported.
define i8 @bad_phi_of_value_stored_on_one_path_in_loop(ptr %argv, i1 %c, i1 %d, i64 %n) {
entry:
  %s = alloca i64
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %join ]
  %a = load i64, ptr %argv
  store i64 %a, ptr %s
  br i1 %c, label %conv, label %join
conv:
  %b = call i64 @rb_obj_as_string(i64 %a)
  br i1 %d, label %one, label %two
one:
  store i64 %b, ptr %s
  br label %mid
two:
  br label %mid
mid:
  br label %join
join:
  %v = phi i64 [ %a, %loop ], [ %b, %mid ]
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %i1 = add i64 %i, 1
  %done = icmp eq i64 %i1, %n
  br i1 %done, label %exit, label %loop
exit:
  ret i8 %ch
}
