; The addresses of the slot of v reaching stores and calls in various ways. In
; each function, the slot escapes (to an asm as a memory input, as by
; RB_GC_GUARD) and holds v, a pointer into v is taken, and the GC call
; rb_ary_new follows the store or call, before the read through the pointer.
@.str = private constant [2 x i8] c"x\00"

declare i64 @rb_str_new_cstr(ptr)
declare i64 @rb_ary_new()
declare void @may_overwrite(ptr)
declare void @protect(ptr, i64)
declare i64 @rb_vm_invoke_proc(ptr, ptr, i32, ptr, i32, i64)

; A pointer variable holds the address of the slot or of another one, by the
; path. A call receiving it may store over v. Reported.
define i8 @bad_ambiguous_holder(i1 %c) {
entry:
  %s = alloca i64
  %other = alloca i64
  %holder = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  store i64 4, ptr %other
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  br i1 %c, label %a, label %b
a:
  store ptr %s, ptr %holder
  br label %j
b:
  store ptr %other, ptr %holder
  br label %j
j:
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %h = load ptr, ptr %holder
  call void @may_overwrite(ptr %h)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; GEPs of +16 and -16 come back to the slot. Reported.
define i8 @bad_gep_back_to_slot() {
entry:
  %s = alloca [3 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %q = getelementptr i8, ptr %s, i64 16
  %r = getelementptr i8, ptr %q, i64 -16
  call void @may_overwrite(ptr %r)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; GEPs of +4 and +4 reach the next field, past v. Not reported (boundary).
define i8 @ok_geps_past_value() {
entry:
  %s = alloca [3 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %q = getelementptr i8, ptr %s, i64 4
  %r = getelementptr i8, ptr %q, i64 4
  call void @may_overwrite(ptr %r)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; A store through a select of the slot and another one may overwrite v.
; Reported.
define i8 @bad_store_through_select(i1 %c) {
entry:
  %s = alloca i64
  %other = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %p = select i1 %c, ptr %s, ptr %other
  store i64 0, ptr %p
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %o = load i64, ptr %other
  ret i8 %ch
}

; v is stored only through such a select, so the slot may not hold v.
; Reported.
define i8 @bad_value_stored_through_select(i1 %c) {
entry:
  %s = alloca i64
  %other = alloca i64
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %p = select i1 %c, ptr %s, ptr %other
  store i64 %v, ptr %p
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %o = load i64, ptr %other
  ret i8 %ch
}

; The address of the slot is passed as an integer, as the data of a callback
; (rb_protect(func, (VALUE)&v, &state)), which may store over v. Reported.
define i8 @bad_slot_address_as_integer(ptr %func) {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %i = ptrtoint ptr %s to i64
  call void @protect(ptr %func, i64 %i)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; rb_vm_invoke_proc only reads argv, but receives the slot as another
; argument. Reported.
define i8 @bad_slot_to_other_argument_of_function_reading_values(ptr %ec) {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %r = call i64 @rb_vm_invoke_proc(ptr %ec, ptr %s, i32 0, ptr null, i32 0, i64 0)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same, receiving the slot as argv. Not reported (boundary).
define i8 @ok_slot_to_argv_of_function_reading_values(ptr %ec, ptr %proc) {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %r = call i64 @rb_vm_invoke_proc(ptr %ec, ptr %proc, i32 1, ptr %s, i32 0, i64 0)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; mem is the slot or buf by the path, as in rb_struct_new, and the store
; through it overwrites v on the path where it is the slot. Reported.
define i8 @bad_store_through_phi_pointing_to_slot(i1 %c, ptr %buf) {
entry:
  %s = alloca [4 x i64]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  br i1 %c, label %a, label %j
a:
  br label %j
j:
  %mem = phi ptr [ %s, %entry ], [ %buf, %a ]
  store i64 8, ptr %mem
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same with mem computed before v, where the paths to confirm the report
; start. Reported.
define i8 @bad_address_computed_before_value(i1 %c, ptr %buf) {
entry:
  %s = alloca [4 x i64]
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  br i1 %c, label %a, label %j
a:
  br label %j
j:
  %mem = phi ptr [ %s, %entry ], [ %buf, %a ]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  store i64 8, ptr %mem
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

declare void @read_holder(ptr readonly)
declare void @set_holder(ptr)
declare ptr @identity(ptr returned readnone) memory(none) nounwind willreturn

; A call receiving the address of a pointer variable holding the address of
; the slot only reads the variable, but may store through the address it
; reads there. Reported.
define i8 @bad_holder_to_call_reading_it() {
entry:
  %s = alloca i64
  %holder = alloca ptr
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %s, ptr %holder
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  call void @read_holder(ptr %holder)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The pointer variable is stored only the address of the slot, but its own
; address is passed to a call, which may store another address there, so v
; stored through it may not be in the slot. Reported.
define i8 @bad_holder_set_by_call(ptr %w) {
entry:
  %s = alloca i64
  %holder = alloca ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  store ptr %s, ptr %holder
  call void @set_holder(ptr %holder)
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

; The address of the slot is in a field of a struct, whose address is passed
; to a callback (rb_protect(func, (VALUE)&args, &state)), which may store over
; v through the field. Reported.
define i8 @bad_slot_address_in_struct_field(ptr %func) {
entry:
  %s = alloca i64
  %args = alloca [2 x ptr]
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %field = getelementptr i8, ptr %args, i64 8
  store ptr %s, ptr %field
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %ai = ptrtoint ptr %args to i64
  call void @protect(ptr %func, i64 %ai)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The address of the slot as an integer is in a local variable before it is
; passed to the callback. Reported.
define i8 @bad_slot_address_as_integer_in_variable(ptr %func) {
entry:
  %s = alloca i64
  %data = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %i = ptrtoint ptr %s to i64
  store i64 %i, ptr %data
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %d = load i64, ptr %data
  call void @protect(ptr %func, i64 %d)
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; A call returning its argument, the address of the slot, and a store over v
; through what it returns. Reported.
define i8 @bad_store_through_returned_address() {
entry:
  %s = alloca i64
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %r = call ptr @identity(ptr %s)
  store i64 0, ptr %r
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; v is taken out of the slot, then stored through a pointer variable holding
; the address of the slot or of another one by the path, so it may not be in
; the slot. Reported.
define i8 @bad_value_stored_through_ambiguous_holder(i1 %c) {
entry:
  %s = alloca i64
  %other = alloca i64
  %holder = alloca ptr
  call void asm sideeffect "", "*m"(ptr elementtype(i64) %s)
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %v, ptr %s
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  br i1 %c, label %a, label %b
a:
  store ptr %s, ptr %holder
  br label %j
b:
  store ptr %other, ptr %holder
  br label %j
j:
  store i64 0, ptr %s
  %p = load ptr, ptr %holder
  store i64 %v, ptr %p
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %o = load i64, ptr %other
  ret i8 %ch
}

; v is read through an address chosen by a select between two slots, one
; holding the argument and the other a new string. Reported, also with
; -gc-guard-check-fresh-only.
define i8 @bad_load_through_select_of_slots(i64 %arg, i1 %c) {
entry:
  %a = alloca i64
  %b = alloca i64
  store i64 %arg, ptr %a
  %s = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %s, ptr %b
  call void asm sideeffect "", "*m,*m"(ptr elementtype(i64) %a, ptr elementtype(i64) %b)
  %p = select i1 %c, ptr %a, ptr %b
  %v = load i64, ptr %p
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same through a phi. Reported, also with -gc-guard-check-fresh-only.
define i8 @bad_load_through_phi_of_slots(i64 %arg, i1 %c) {
entry:
  %a = alloca i64
  %b = alloca i64
  store i64 %arg, ptr %a
  %s = call i64 @rb_str_new_cstr(ptr @.str)
  store i64 %s, ptr %b
  call void asm sideeffect "", "*m,*m"(ptr elementtype(i64) %a, ptr elementtype(i64) %b)
  br i1 %c, label %l, label %r
l:
  br label %j
r:
  br label %j
j:
  %p = phi ptr [ %a, %l ], [ %b, %r ]
  %v = load i64, ptr %p
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; v is read through an address chosen by a select between two elements of
; an array given as an argument, referred to from elsewhere. Reported only
; without -gc-guard-check-fresh-only (boundary).
define i8 @bad_load_through_select_in_argument(ptr %argv, i1 %c) {
entry:
  %e1 = getelementptr i8, ptr %argv, i64 8
  %p = select i1 %c, ptr %argv, ptr %e1
  %v = load i64, ptr %p
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; v is read from a slot holding a new string through a chain of twelve
; GEPs, more than LLVM looks through by default (10), and the slot is written
; after, so that it does not keep v. Reported, also with
; -gc-guard-check-fresh-only.
define i8 @bad_load_through_long_chain_to_slot() {
entry:
  %a = alloca [16 x i64]
  %s = call i64 @rb_str_new_cstr(ptr @.str)
  %e12 = getelementptr i8, ptr %a, i64 96
  store i64 %s, ptr %e12
  call void asm sideeffect "", "*m"(ptr elementtype([16 x i64]) %a)
  %g1 = getelementptr i8, ptr %a, i64 8
  %g2 = getelementptr i8, ptr %g1, i64 8
  %g3 = getelementptr i8, ptr %g2, i64 8
  %g4 = getelementptr i8, ptr %g3, i64 8
  %g5 = getelementptr i8, ptr %g4, i64 8
  %g6 = getelementptr i8, ptr %g5, i64 8
  %g7 = getelementptr i8, ptr %g6, i64 8
  %g8 = getelementptr i8, ptr %g7, i64 8
  %g9 = getelementptr i8, ptr %g8, i64 8
  %g10 = getelementptr i8, ptr %g9, i64 8
  %g11 = getelementptr i8, ptr %g10, i64 8
  %g12 = getelementptr i8, ptr %g11, i64 8
  %v = load i64, ptr %g12
  store i64 0, ptr %a
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; v is read through an address chosen by a select between two slots, both
; holding the argument. Reported only without -gc-guard-check-fresh-only
; (boundary: each address is followed).
define i8 @bad_load_through_select_of_slots_of_argument(i64 %arg, i1 %c) {
entry:
  %a = alloca i64
  %b = alloca i64
  store i64 %arg, ptr %a
  store i64 %arg, ptr %b
  call void asm sideeffect "", "*m,*m"(ptr elementtype(i64) %a, ptr elementtype(i64) %b)
  %p = select i1 %c, ptr %a, ptr %b
  %v = load i64, ptr %p
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; v is read through an address chosen around a loop, from a slot holding the
; argument or an array of the argument and a new string, moved by an element
; in the loop. Reported, also with -gc-guard-check-fresh-only, as the offset
; is not known.
define i8 @bad_load_through_phi_of_slots_in_loop(i64 %arg, i1 %c, i1 %d) {
entry:
  %a = alloca [2 x i64]
  %b = alloca i64
  store i64 %arg, ptr %a
  %s = call i64 @rb_str_new_cstr(ptr @.str)
  %a1 = getelementptr i8, ptr %a, i64 8
  store i64 %s, ptr %a1
  store i64 %arg, ptr %b
  call void asm sideeffect "", "*m,*m"(ptr elementtype([2 x i64]) %a, ptr elementtype(i64) %b)
  br label %loop
loop:
  %p = phi ptr [ %b, %entry ], [ %q, %loop ]
  %next = getelementptr i8, ptr %p, i64 8
  %q = select i1 %c, ptr %a, ptr %next
  br i1 %d, label %loop, label %done
done:
  %v = load i64, ptr %p
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; The same with arrays given as arguments, referred to from elsewhere.
; Reported only without -gc-guard-check-fresh-only (boundary: the address
; around the loop is followed once).
define i8 @bad_load_through_phi_of_arguments_in_loop(ptr %argv1, ptr %argv2, i1 %c, i1 %d) {
entry:
  br label %loop
loop:
  %p = phi ptr [ %argv1, %entry ], [ %q, %loop ]
  %next = getelementptr i8, ptr %p, i64 8
  %q = select i1 %c, ptr %argv2, ptr %next
  br i1 %d, label %loop, label %done
done:
  %v = load i64, ptr %p
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}
