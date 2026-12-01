#include "ruby/ruby.h"

/* Where values loaded from slots and returned by functions in the module come
 * from, for -gc-guard-check-fresh-only. Each function takes a pointer into v,
 * calls rb_ary_new (which may trigger GC) and reads through the pointer, with
 * v no longer on the stack, so all of them are reported without the option. */

VALUE some_value(void);

/* s is converted by StringValue in a block, which may write a new string
 * (from #to_str) to its slot. Reported. */
long
bad_string_value_in_block(VALUE arg)
{
    const char *p;
    {
        VALUE s = arg;
        StringValue(s);
        p = RSTRING_PTR(s);
    }
    rb_ary_new();
    return p[0];
}

/* The same with the argument only stored to the slot, and the address of the
 * slot taken by a call known not to write there. Not reported (boundary). */
long
ok_slot_only_stored_in_block(VALUE arg)
{
    const char *p;
    {
        VALUE s = arg;
        RB_GC_GUARD(s);
        p = RSTRING_PTR(s);
    }
    rb_ary_new();
    return p[0];
}

/* Returns the VALUE its argument points to */
static VALUE __attribute__((noinline))
first(const VALUE *argv)
{
    return argv[0];
}

/* v is read through argv, an object referred to from there. Not reported. */
long
ok_first_of_argv(VALUE ary)
{
    VALUE v = first(RARRAY_CONST_PTR(ary));
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* v is read through the address of a local variable holding a new string.
 * Reported. */
long
bad_first_of_local_new_value(void)
{
    VALUE v;
    {
        VALUE s = rb_str_new_cstr("x");
        v = first(&s);
    }
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* May be replaced at link time by a definition returning a new object */
__attribute__((weak, noinline)) VALUE
weak_identity(VALUE x)
{
    return x;
}

struct holder { VALUE s; };

/* v is returned by a weak function given an object referred to by a struct.
 * Reported, as the body run may be another. */
long
bad_weak_identity_of_existing(struct holder *h)
{
    VALUE v = weak_identity(h->s);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The same with a function whose body is the one run. Not reported. */
static VALUE __attribute__((noinline))
identity(VALUE x)
{
    return x;
}

long
ok_identity_of_existing(struct holder *h)
{
    VALUE v = identity(h->s);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The argument of k reaches bad_reached_by_two_paths both directly and
 * through a chain of calls deeper than followed. The caller of k passes a
 * new string. Reported, whichever path is followed first. */
static long __attribute__((noinline)) bad_reached_by_two_paths(VALUE v);
static long __attribute__((noinline)) c3(VALUE a);

static long __attribute__((noinline))
k(VALUE x)
{
    long r = c3(x);
    return r + bad_reached_by_two_paths(x);
}

long
caller_of_k(void)
{
    return k(rb_str_new_cstr("x"));
}

static long __attribute__((noinline))
c1(VALUE a)
{
    return bad_reached_by_two_paths(a);
}

static long __attribute__((noinline))
c2(VALUE a)
{
    return c1(a);
}

static long __attribute__((noinline))
c3(VALUE a)
{
    return c2(a);
}

static long __attribute__((noinline))
bad_reached_by_two_paths(VALUE v)
{
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The same with the direct call after the chain in the file */
static long __attribute__((noinline)) bad_reached_by_two_paths_2(VALUE v);

static long __attribute__((noinline))
d1(VALUE a)
{
    return bad_reached_by_two_paths_2(a);
}

static long __attribute__((noinline))
d2(VALUE a)
{
    return d1(a);
}

static long __attribute__((noinline))
d3(VALUE a)
{
    return d2(a);
}

static long __attribute__((noinline))
k2(VALUE x)
{
    long r = d3(x);
    return r + bad_reached_by_two_paths_2(x);
}

long
caller_of_k2(void)
{
    return k2(rb_str_new_cstr("x"));
}

static long __attribute__((noinline))
bad_reached_by_two_paths_2(VALUE v)
{
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

VALUE *volatile g_slot;
void some_unknown_function(void);

/* The address of the slot of s is put in a global, through which a new
 * object may be stored there unseen. Reported. */
long
bad_slot_address_to_global_in_block(VALUE arg)
{
    const char *p;
    {
        VALUE s = arg;
        g_slot = &s;
        some_unknown_function();
        p = RSTRING_PTR(s);
    }
    rb_ary_new();
    return p[0];
}

/* v is read through the address of a local variable converted by
 * StringValue, which may write a new string there. Reported. */
long
bad_first_of_converted_local(VALUE arg)
{
    VALUE v;
    {
        VALUE s = arg;
        StringValue(s);
        v = first(&s);
    }
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Returns the second VALUE its argument points to */
static VALUE __attribute__((noinline))
second(const VALUE *args)
{
    return args[1];
}

/* v is read through a local array at its second element, a new string.
 * Reported. */
long
bad_second_of_local_array(VALUE arg)
{
    VALUE v;
    {
        VALUE args[2];
        args[0] = arg;
        args[1] = rb_str_new_cstr("x");
        v = second(args);
    }
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The same through the address of the second element. Reported. */
long
bad_first_of_second_element(VALUE arg)
{
    VALUE v;
    {
        VALUE args[2];
        args[0] = arg;
        args[1] = rb_str_new_cstr("x");
        v = first(&args[1]);
    }
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The same at the first element, the argument. Not reported (boundary: the
 * new string in the second element is not read). */
long
ok_first_of_local_array(VALUE arg)
{
    VALUE v;
    {
        VALUE args[2];
        args[0] = arg;
        args[1] = rb_str_new_cstr("x");
        v = first(args);
    }
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

void escape(VALUE *args);

/* v is loaded from the second element of a local array, a new string.
 * Reported. */
long
bad_load_of_local_array_element(VALUE arg)
{
    const char *p;
    {
        VALUE args[2];
        args[0] = arg;
        args[1] = rb_str_new_cstr("x");
        escape(args);
        p = RSTRING_PTR(args[1]);
    }
    rb_ary_new();
    return p[0];
}

/* The same from the first element, written by a call taking the address of
 * the array as well. Reported, as the call may write a new object there. */
long
bad_load_of_local_array_first(VALUE arg)
{
    const char *p;
    {
        VALUE args[2];
        args[0] = arg;
        args[1] = rb_str_new_cstr("x");
        escape(args);
        p = RSTRING_PTR(args[0]);
    }
    rb_ary_new();
    return p[0];
}

/* s is written by rb_scan_args with a format of numbers only, which writes
 * elements of argv or nil. Not reported. */
long
ok_scan_args_numbers(int argc, VALUE *argv)
{
    const char *p;
    {
        VALUE s;
        (rb_scan_args)(argc, argv, "1", &s);
        p = RSTRING_PTR(s);
    }
    rb_ary_new();
    return p[0];
}

/* The same with rb_scan_args_kw */
long
ok_scan_args_kw_numbers(int argc, VALUE *argv)
{
    const char *p;
    {
        VALUE s;
        (rb_scan_args_kw)(RB_SCAN_ARGS_PASS_CALLED_KEYWORDS, argc, argv, "1", &s);
        p = RSTRING_PTR(s);
    }
    rb_ary_new();
    return p[0];
}

/* With "*", rb_scan_args writes a new Array of the rest. Reported. */
long
bad_scan_args_rest(int argc, VALUE *argv)
{
    const char *p;
    {
        VALUE rest;
        (rb_scan_args)(argc, argv, "*", &rest);
        p = RSTRING_PTR(rest);
    }
    rb_ary_new();
    return p[0];
}

/* rb_scan_args given a local array of a new string as argv, which it writes
 * to s. Reported. */
long
bad_scan_args_from_local_array(void)
{
    const char *p;
    {
        VALUE args[1] = {rb_str_new_cstr("x")};
        VALUE s;
        (rb_scan_args)(1, args, "1", &s);
        p = RSTRING_PTR(s);
    }
    rb_ary_new();
    return p[0];
}

struct values { int argc; const VALUE *argv; };

/* The same with argv held by a struct, an array referred to from elsewhere.
 * Not reported (boundary). */
long
ok_scan_args_from_held_array(const struct values *vs)
{
    const char *p;
    {
        VALUE s;
        (rb_scan_args)(vs->argc, vs->argv, "1", &s);
        p = RSTRING_PTR(s);
    }
    rb_ary_new();
    return p[0];
}

/* A format not known as a constant. Reported. */
long
bad_scan_args_format_unknown(int argc, VALUE *argv, const char *fmt)
{
    const char *p;
    {
        VALUE s;
        (rb_scan_args)(argc, argv, fmt, &s);
        p = RSTRING_PTR(s);
    }
    rb_ary_new();
    return p[0];
}

/* Returns the VALUE at an index not known as a constant */
static VALUE __attribute__((noinline))
nth(const VALUE *args, long i)
{
    return args[i];
}

/* v is read from a local array at an index not known. Reported, as it may
 * be the new string. */
long
bad_nth_of_local_array(VALUE arg, long i)
{
    VALUE v;
    {
        VALUE args[2];
        args[0] = arg;
        args[1] = rb_str_new_cstr("x");
        v = nth(args, i);
    }
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* v is in a local variable, part of which is overwritten (as a union), so
 * what is read is not the value stored. Reported. */
long
bad_partly_overwritten_local(VALUE arg)
{
    const char *p;
    {
        union { VALUE v; unsigned int h[2]; } u;
        u.v = arg;
        __asm__("" : : "m"(u));
        u.h[1] = 0;
        __asm__("" : : "m"(u));
        p = RSTRING_PTR(u.v);
    }
    rb_ary_new();
    return p[0];
}

/* The same with the whole value stored again. Not reported (boundary). */
long
ok_wholly_overwritten_local(VALUE arg)
{
    const char *p;
    {
        union { VALUE v; unsigned int h[2]; } u;
        u.v = arg;
        __asm__("" : : "m"(u));
        u.v = arg;
        __asm__("" : : "m"(u));
        p = RSTRING_PTR(u.v);
    }
    rb_ary_new();
    return p[0];
}

/* v is read from a local array at the address of an element not known.
 * Reported, as it may be the new string. */
long
bad_first_of_variable_element(VALUE arg, long i)
{
    VALUE v;
    {
        VALUE args[2];
        args[0] = arg;
        args[1] = rb_str_new_cstr("x");
        v = first(&args[i]);
    }
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}
