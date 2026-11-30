#include "ruby/ruby.h"

/* With -gc-guard-check-fresh-only, only the reports where v may be a new
 * object referred to from nowhere else are kept. Each function takes a
 * pointer into v, calls rb_ary_new (which may trigger GC) and reads through
 * the pointer, so all of them are reported without the option. */

/* v converted by rb_check_string_type, which may return a new string (from
 * #to_str). Reported. */
long
bad_converted_value(VALUE arg)
{
    VALUE v = rb_check_string_type(arg);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* v returned by a method, possibly a new object (as #inspect). Reported. */
long
bad_method_result(VALUE obj)
{
    VALUE v = rb_funcall(obj, rb_intern("inspect"), 0);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* v read from an instance variable, referred to by the object. Not reported
 * (boundary: a call returning an existing object). */
long
ok_instance_variable(VALUE obj)
{
    VALUE v = rb_ivar_get(obj, rb_intern("@s"));
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* v read from a field of a struct, referred to by it. Not reported. */
struct holder { VALUE s; };

long
ok_loaded_from_struct(struct holder *h)
{
    VALUE v = h->s;
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* v read from an element of an array, referred to by it. Not reported. */
long
ok_array_element(VALUE ary)
{
    VALUE v = rb_ary_entry(ary, 0);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* An argument passed a new string by a caller that does not use it after the
 * call. Reported. */
static long __attribute__((noinline))
bad_callee_of_new_value(VALUE v)
{
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
caller_of_new_value(void)
{
    return bad_callee_of_new_value(rb_str_new_cstr("x"));
}

/* An argument passed elements of an array only, referred to by it. Not
 * reported, though reported without the option, as the callers do not use
 * the values after the calls. */
static long __attribute__((noinline))
ok_callee_of_array_elements(VALUE v)
{
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
caller_of_array_elements(VALUE ary)
{
    return ok_callee_of_array_elements(rb_ary_entry(ary, 0)) +
        ok_callee_of_array_elements(rb_ary_entry(ary, 1));
}

/* A function with external linkage, passed a new string by a caller in the
 * module. Reported. */
long __attribute__((noinline))
bad_external_callee_of_new_value(VALUE v)
{
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
caller_of_external_callee(VALUE obj)
{
    return bad_external_callee_of_new_value(rb_obj_as_string(obj));
}

/* A function with external linkage and no caller in the module. Not reported:
 * its callers are not known. */
long
ok_external_callee_without_callers(VALUE v)
{
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* An argument passed a new string by a caller that uses it after the call,
 * so keeps it alive. Not reported (boundary). */
static long __attribute__((noinline))
ok_callee_of_kept_new_value(VALUE v)
{
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
caller_keeping_new_value(void)
{
    VALUE s = rb_str_new_cstr("x");
    long r = ok_callee_of_kept_new_value(s);
    return r + RSTRING_LEN(s);
}

/* The same with external linkage: reported without the option, as its
 * callers elsewhere are not known, but not with it, as the only caller in the
 * module keeps the new string. */
long __attribute__((noinline))
ok_external_callee_of_kept_new_value(VALUE v)
{
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
caller_keeping_new_value_for_external(void)
{
    VALUE s = rb_str_new_cstr("x");
    long r = ok_external_callee_of_kept_new_value(s);
    return r + RSTRING_LEN(s);
}
