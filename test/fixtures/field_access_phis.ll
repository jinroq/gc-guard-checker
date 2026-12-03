; Fields read after rb_ary_new (which may trigger GC) through a phi or a
; select of pointers, which clang merges into a phi of VALUEs from C (as
; rb_rational_cmp reads the fields of the Rational given or of a new one made
; of an Integer given). The value a pointer takes on the paths from the
; object is the address of the object itself, which the GC finds in the
; register holding it, or a pointer into the object, which it does not.
; (A phi of the address of the object and of a field in it is taken as the
; object, as collectValueAliases does.)

declare i64 @rb_ary_new()

; Not reported: the address of either object, given or new
define i64 @ok_field_of_either_object(i64 %given, i1 %c) {
entry:
  br i1 %c, label %new, label %old

new:
  %n = call i64 @rb_ary_new()
  %pn = inttoptr i64 %n to ptr
  %gn = getelementptr i8, ptr %pn, i64 24
  store i64 4, ptr %gn
  br label %join

old:
  %po = inttoptr i64 %given to ptr
  %go = getelementptr i8, ptr %po, i64 32
  store i64 4, ptr %go
  br label %join

join:
  %p = phi ptr [ %pn, %new ], [ %po, %old ]
  %f = getelementptr i8, ptr %p, i64 16
  store i64 4, ptr %f
  %a = call i64 @rb_ary_new()
  %r = load i64, ptr %f
  ret i64 %r
}

; Not reported: the same by a select
define i64 @ok_field_of_either_object_selected(i64 %given, i1 %c) {
entry:
  %n = call i64 @rb_ary_new()
  %pn = inttoptr i64 %n to ptr
  %po = inttoptr i64 %given to ptr
  %p = select i1 %c, ptr %pn, ptr %po
  %f = getelementptr i8, ptr %p, i64 16
  store i64 4, ptr %f
  %a = call i64 @rb_ary_new()
  %r = load i64, ptr %f
  ret i64 %r
}

; Reported: a pointer to either field, not to the object (edge)
define i64 @bad_either_field(i1 %c) {
entry:
  %v = call i64 @rb_ary_new()
  %p = inttoptr i64 %v to ptr
  %g = getelementptr i8, ptr %p, i64 16
  store i64 4, ptr %g
  br i1 %c, label %first, label %second

first:
  br label %join

second:
  %f = getelementptr i8, ptr %p, i64 24
  br label %join

join:
  %q = phi ptr [ %g, %first ], [ %f, %second ]
  %a = call i64 @rb_ary_new()
  %r = load i64, ptr %q
  ret i64 %r
}

; Reported: the same by a select (edge)
define i64 @bad_either_field_selected(i1 %c) {
entry:
  %v = call i64 @rb_ary_new()
  %p = inttoptr i64 %v to ptr
  %g = getelementptr i8, ptr %p, i64 16
  store i64 4, ptr %g
  %f = getelementptr i8, ptr %p, i64 24
  %q = select i1 %c, ptr %f, ptr %g
  %a = call i64 @rb_ary_new()
  %r = load i64, ptr %q
  ret i64 %r
}
