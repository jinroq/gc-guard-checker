#include "ruby/ruby.h"

/* rb_io_taint_check, returning its first argument, given a constant: the
 * constant is not an object, so it is not an alias of the value returned
 * (and the analysis does not crash on it). Each function reads through a
 * pointer into the value returned after rb_ary_new (which may trigger GC). */

VALUE rb_io_taint_check(VALUE);

/* Reported */
long
bad_taint_check_of_constant(void)
{
    VALUE v = rb_io_taint_check(Qnil);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The value returned given again, the result read: v is kept in the
 * volatile slot. Not reported. */
long
ok_taint_check_of_constant_kept(void)
{
    VALUE v = rb_io_taint_check(Qnil);
    VALUE w = rb_io_taint_check(v);
    const char *p = RSTRING_PTR(w);
    volatile VALUE s = v;
    rb_ary_new();
    return p[0] + (s != 0);
}
