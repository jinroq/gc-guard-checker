; New strings given to functions defined in the module with two returns,
; which write them to a global variable before both, or before one only, for
; -gc-guard-check-fresh-only (see fresh_written_by_callee.c, from C of which
; clang merges the returns). Each function reads through a pointer into the
; string after rb_ary_new, with the string itself no longer used, so all of
; them are reported without the option.
@.str = private constant [2 x i8] c"x\00"
@g_value = global i64 0

declare i64 @rb_str_new_cstr(ptr)
declare i64 @rb_ary_new()

; Writes v before each return
define internal void @store_before_both(i64 %v, i1 %c) noinline {
entry:
  br i1 %c, label %a, label %b
a:
  store i64 %v, ptr @g_value
  ret void
b:
  store volatile i64 %v, ptr @g_value
  ret void
}

; Writes v before the first return only
define internal void @store_before_one(i64 %v, i1 %c) noinline {
entry:
  br i1 %c, label %a, label %b
a:
  store i64 %v, ptr @g_value
  ret void
b:
  ret void
}

; Not reported
define i8 @ok_written_before_both_returns(i1 %c) {
entry:
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  call void @store_before_both(i64 %v, i1 %c)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}

; Reported (edge)
define i8 @bad_written_before_one_return(i1 %c) {
entry:
  %v = call i64 @rb_str_new_cstr(ptr @.str)
  call void @store_before_one(i64 %v, i1 %c)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a2 = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  ret i8 %ch
}
