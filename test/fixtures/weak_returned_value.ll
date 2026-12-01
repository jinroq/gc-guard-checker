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

; Returns argv[1] or argv[0] by the path, with a return for each (clang
; merges them into one load at an offset chosen by a select)
define internal i64 @first_or_second(i32 %argc, ptr readonly captures(none) %argv) noinline {
entry:
  %many = icmp sgt i32 %argc, 1
  br i1 %many, label %second, label %first

second:
  %p1 = getelementptr i8, ptr %argv, i64 8
  %v1 = load i64, ptr %p1
  ret i64 %v1

first:
  %v0 = load i64, ptr %argv
  ret i64 %v0
}

; Not reported: the value is an element of argv of the method, whichever
; path is taken
define internal i64 @ok_value_from_first_or_second(i32 %argc, ptr %argv, i64 %self) {
entry:
  %v = call i64 @first_or_second(i32 %argc, ptr %argv)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %r = zext i8 %ch to i64
  ret i64 %r
}

; Reported, also with -gc-guard-check-fresh-only: the function is given a
; local array of the argument and a new string, and may return either
define internal i64 @bad_value_from_first_or_second_of_local_array(i32 %argc, ptr %argv, i64 %self) {
entry:
  %args = alloca [2 x i64]
  store i64 %self, ptr %args
  %s = call i64 @rb_str_new_cstr(ptr @.str)
  %e1 = getelementptr i8, ptr %args, i64 8
  store i64 %s, ptr %e1
  %v = call i64 @first_or_second(i32 2, ptr %args)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %r = zext i8 %ch to i64
  ret i64 %r
}

; Returns argv[0] or its third argument by the path
define internal i64 @first_or_third_argument(i32 %argc, ptr readonly captures(none) %argv, i64 %x) noinline {
entry:
  %some = icmp sgt i32 %argc, 0
  br i1 %some, label %first, label %third

first:
  %v0 = load i64, ptr %argv
  ret i64 %v0

third:
  ret i64 %x
}

; Reported (boundary): what is returned is not always read through argv, and
; the third argument is a new string
define internal i64 @bad_value_from_first_or_third_argument(i32 %argc, ptr %argv, i64 %self) {
entry:
  %s = call i64 @rb_str_new_cstr(ptr @.str)
  %v = call i64 @first_or_third_argument(i32 %argc, ptr %argv, i64 %s)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %r = zext i8 %ch to i64
  ret i64 %r
}

; Returns its argument (as the returned attribute says), reading nothing
declare ptr @same_pointer(ptr returned readnone) nounwind willreturn memory(none)

; Returns argv[1], reading it through what same_pointer returns
define internal i64 @second_through_returned(i32 %argc, ptr readonly captures(none) %argv) noinline {
entry:
  %q = call ptr @same_pointer(ptr %argv)
  %p1 = getelementptr i8, ptr %q, i64 8
  %v1 = load i64, ptr %p1
  ret i64 %v1
}

; Not reported: the value is argv[1] of the method
define internal i64 @ok_value_from_second_through_returned(i32 %argc, ptr %argv, i64 %self) {
entry:
  %v = call i64 @second_through_returned(i32 %argc, ptr %argv)
  %obj = inttoptr i64 %v to ptr
  %f = getelementptr i8, ptr %obj, i64 24
  %ptr = load ptr, ptr %f
  %a = call i64 @rb_ary_new()
  %ch = load i8, ptr %ptr
  %r = zext i8 %ch to i64
  ret i64 %r
}

declare i64 @rb_str_new_cstr(ptr)

define void @Init_weak_returned_value(i64 %c) {
entry:
  call void @rb_define_method(i64 %c, ptr @.str, ptr @ok_value_from_first, i32 -1)
  call void @rb_define_method(i64 %c, ptr @.str, ptr @bad_value_from_weak_first, i32 -1)
  call void @rb_define_method(i64 %c, ptr @.str, ptr @ok_value_from_first_or_second, i32 -1)
  call void @rb_define_method(i64 %c, ptr @.str, ptr @bad_value_from_first_or_second_of_local_array, i32 -1)
  call void @rb_define_method(i64 %c, ptr @.str, ptr @bad_value_from_first_or_third_argument, i32 -1)
  call void @rb_define_method(i64 %c, ptr @.str, ptr @ok_value_from_second_through_returned, i32 -1)
  ret void
}
