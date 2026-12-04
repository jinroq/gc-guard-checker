; Two phis in the same block merging the same values, but where the phi of
; v takes a constant (as clang splits spat in rb_str_split_m into two phis,
; differing only on the path taking no pattern, where one is Qnil). The other
; phi is v whenever v is an object, so its use after rb_ary_new keeps v.
; Each function reads through a pointer into the phi of v after rb_ary_new.
@.str = private constant [2 x i8] c"x\00"

declare i64 @rb_str_new_cstr(ptr)
declare i64 @rb_ary_new()
declare void @use(i64)

; The twin takes another value where the phi of v takes Qnil. Not reported.
define i8 @ok_twin_differing_where_constant(i1 %c) {
entry:
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %w = call i64 @rb_str_new_cstr(ptr @.str)
  br i1 %c, label %a, label %b
a:
  br label %j
b:
  br label %j
j:
  %p = phi i64 [ %v, %a ], [ 4, %b ]
  %q = phi i64 [ %v, %a ], [ %w, %b ]
  %obj = inttoptr i64 %p to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void @use(i64 %q)
  ret i8 %ch
}

; The same values on every path. Not reported (boundary).
define i8 @ok_twin_identical(i1 %c) {
entry:
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %w = call i64 @rb_str_new_cstr(ptr @.str)
  br i1 %c, label %a, label %b
a:
  br label %j
b:
  br label %j
j:
  %p = phi i64 [ %v, %a ], [ %w, %b ]
  %q = phi i64 [ %v, %a ], [ %w, %b ]
  %obj = inttoptr i64 %p to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void @use(i64 %q)
  ret i8 %ch
}

; The twin takes another object where the phi of v takes one. Reported.
define i8 @bad_twin_differing_where_object(i1 %c) {
entry:
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %w = call i64 @rb_str_new_cstr(ptr @.str)
  %u = call i64 @rb_str_new_cstr(ptr @.str)
  br i1 %c, label %a, label %b
a:
  br label %j
b:
  br label %j
j:
  %p = phi i64 [ %v, %a ], [ %u, %b ]
  %q = phi i64 [ %v, %a ], [ %w, %b ]
  %obj = inttoptr i64 %p to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void @use(i64 %q)
  ret i8 %ch
}

; The twin takes Qnil where the phi of v takes v. Reported (edge: the
; constant is in the twin).
define i8 @bad_twin_constant_where_object(i1 %c) {
entry:
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %w = call i64 @rb_str_new_cstr(ptr @.str)
  br i1 %c, label %a, label %b
a:
  br label %j
b:
  br label %j
j:
  %p = phi i64 [ %v, %a ], [ %w, %b ]
  %q = phi i64 [ %v, %a ], [ 4, %b ]
  %obj = inttoptr i64 %p to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void @use(i64 %q)
  ret i8 %ch
}

; A phi in another block taking the same values. Reported (edge: only phis
; of the same block are twins).
define i8 @bad_phi_in_other_block(i1 %c, i1 %d) {
entry:
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  %w = call i64 @rb_str_new_cstr(ptr @.str)
  br i1 %c, label %a, label %b
a:
  br label %j
b:
  br label %j
j:
  %p = phi i64 [ %v, %a ], [ 4, %b ]
  %obj = inttoptr i64 %p to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  br i1 %d, label %x, label %y
x:
  br label %k
y:
  br label %k
k:
  %q = phi i64 [ %v, %x ], [ %w, %y ]
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  call void @use(i64 %q)
  ret i8 %ch
}
