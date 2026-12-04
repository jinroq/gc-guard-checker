#include "ruby/ruby.h"

/* Values loaded from a field of a struct on the stack whose address escapes
 * (given to fill, as process_options gives its options to proc_options):
 * the struct stays in memory, so a value loaded from it is there when loaded,
 * and stays there while the struct lives and is not written. Each function
 * reads through a pointer into the value after rb_ary_new (which may trigger
 * GC). Writes to the struct are not told apart by field, nor calls given its
 * address by what they write. (The shape of opt->ext.enc.name in
 * ruby_process_options in ruby.c.) */

struct options { int n; VALUE a; VALUE b; VALUE list[4]; };

void fill(struct options *o);

/* Not reported */
long
ok_field_loaded(void)
{
    struct options o;
    fill(&o);
    const char *p = RSTRING_PTR(o.a);
    rb_ary_new();
    return p[0];
}

/* An element at an index not constant. Not reported. */
long
ok_element_loaded(long i)
{
    struct options o;
    fill(&o);
    const char *p = RSTRING_PTR(o.list[i]);
    rb_ary_new();
    return p[0];
}

/* The value written to another field after the load. Not reported. */
long
ok_value_written_to_other_field(void)
{
    struct options o;
    fill(&o);
    VALUE v = o.a;
    const char *p = RSTRING_PTR(v);
    o.b = v;
    rb_ary_new();
    long c = p[0];
    fill(&o);
    return c;
}

/* The address of an element written after the load (to a pointer variable),
 * not written through. Not reported. */
long
ok_element_address_written_after(void)
{
    struct options o;
    fill(&o);
    const char *p = RSTRING_PTR(o.a);
    VALUE *volatile q = &o.list[1];
    rb_ary_new();
    long c = p[0];
    fill(&o);
    return c + (q != 0);
}

/* Loaded from the start of an array, the slot itself, of which another
 * element is written after: only the VALUE at the start is taken, as for a
 * slot. Not reported (boundary). */
long
ok_start_loaded_other_element_written(void)
{
    VALUE a[2];
    fill((struct options *)a);
    const char *p = RSTRING_PTR(a[0]);
    a[1] = Qnil;
    rb_ary_new();
    long c = p[0];
    fill((struct options *)a);
    return c;
}

/* The same field written after the load. Reported (boundary). */
long
bad_field_overwritten(void)
{
    struct options o;
    fill(&o);
    const char *p = RSTRING_PTR(o.a);
    o.a = Qnil;
    rb_ary_new();
    long c = p[0];
    fill(&o);
    return c;
}

/* Another field written after the load. Reported (edge: fields are not told
 * apart). */
long
bad_other_field_written(void)
{
    struct options o;
    fill(&o);
    const char *p = RSTRING_PTR(o.a);
    o.b = Qnil;
    rb_ary_new();
    long c = p[0];
    fill(&o);
    return c;
}

/* Given to a call after the load, which may write it, before the call.
 * Reported (edge). (A call given it and triggering GC is taken to write it
 * when it returns, as for a slot.) */
long
bad_struct_given_to_call(void)
{
    struct options o;
    fill(&o);
    const char *p = RSTRING_PTR(o.a);
    fill(&o);
    rb_ary_new();
    return p[0];
}

/* The struct ends its lifetime before the call. Reported (edge). */
long
bad_struct_lifetime_ended(void)
{
    const char *p;
    {
        struct options o;
        fill(&o);
        p = RSTRING_PTR(o.a);
    }
    rb_ary_new();
    return p[0];
}
