#include "ruby/ruby.h"

/* Takes a pointer into v across a GC call. Its caller is in
 * fresh_linked_caller.c, passing a new string, so it is reported with
 * -gc-guard-check-fresh-only only when the two files are linked. */
long
bad_callee_in_other_file(VALUE v)
{
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The same, but its caller in the other file passes an element of an array.
 * Not reported. */
long
ok_callee_in_other_file(VALUE v)
{
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}
