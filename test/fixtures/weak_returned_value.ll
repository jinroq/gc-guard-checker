; A method (argc -1) reads the VALUE returned by a function given its argv,
; takes a pointer into it, and calls rb_ary_new before the read through the
; pointer. The functions are written with readonly and captures(none) on
; argv, which clang does not infer for a weak definition.
@.str = private constant [2 x i8] c"m\00"

declare i64 @rb_ary_new()
declare void @rb_define_method(i64, ptr, ptr, i32)

; Returns argv[0], which the VM keeps on its stack
define internal i64 @first(i32 %argc, ptr readonly captures(none) %argv) noinline {
entry:
  %v = load i64, ptr %argv
  ret i64 %v
}

; The same with a weak definition, which another one may replace at link
; time
define weak i64 @weak_first(i32 %argc, ptr readonly captures(none) %argv) noinline {
entry:
  %v = load i64, ptr %argv
  ret i64 %v
}

; Not reported: the value is argv[0] of the method
define internal i64 @ok_value_from_first(i32 %argc, ptr %argv, i64 %self) {
entry:
  %v = call i64 @first(i32 %argc, ptr %argv)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %r = zext i8 %ch to i64
  ret i64 %r
}

; Reported: the body run may return another value
define internal i64 @bad_value_from_weak_first(i32 %argc, ptr %argv, i64 %self) {
entry:
  %v = call i64 @weak_first(i32 %argc, ptr %argv)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %r = zext i8 %ch to i64
  ret i64 %r
}

define void @Init_weak_returned_value(i64 %c) {
entry:
  call void @rb_define_method(i64 %c, ptr @.str, ptr @ok_value_from_first, i32 -1)
  call void @rb_define_method(i64 %c, ptr @.str, ptr @bad_value_from_weak_first, i32 -1)
  ret void
}
