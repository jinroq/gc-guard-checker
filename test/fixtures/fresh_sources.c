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
