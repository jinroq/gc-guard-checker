#include "ruby/ruby.h"

/* Fields of a new object read or written after rb_ary_new (which may trigger
 * GC), with the object itself no longer used. An access at a constant offset
 * from the object is compiled into an instruction addressing it from the
 * register holding the object, which the GC finds, so it is not reported
 * (as rb_rational_cmp reads the fields of a new Rational). */

/* Named as a struct of Ruby objects, which TBAA tells (the headers do not
 * define it) */
struct RStruct { struct RBasic basic; VALUE a; VALUE b[3]; };

long consume(const VALUE *p);

#define NEW_PAIR() ((struct RStruct *)rb_obj_alloc(rb_cObject))

/* Reads a field. Not reported. */
VALUE
ok_field_read(void)
{
    struct RStruct *p = NEW_PAIR();
    p->a = Qnil;
    rb_ary_new();
    return p->a;
}

/* Writes a field. Not reported. */
void
ok_field_written(void)
{
    struct RStruct *p = NEW_PAIR();
    p->a = Qnil;
    rb_ary_new();
    p->a = Qtrue;
}

/* Reads the flags, at the object itself (boundary: offset 0). Not
 * reported. */
VALUE
ok_flags_read(void)
{
    struct RStruct *p = NEW_PAIR();
    rb_ary_new();
    return p->basic.flags;
}

/* Reads an element of an array in the object at a constant index. Not
 * reported. */
VALUE
ok_constant_element_read(void)
{
    struct RStruct *p = NEW_PAIR();
    p->a = Qnil;
    p->b[2] = Qnil;
    rb_ary_new();
    return p->b[2];
}

/* Reads a field in a block other than the one the address is computed in.
 * Not reported. */
VALUE
ok_field_read_in_other_block(int c)
{
    struct RStruct *p = NEW_PAIR();
    VALUE *q = &p->a;
    p->a = Qnil;
    rb_ary_new();
    if (c)
        return *q;
    return Qfalse;
}

/* Reads an element at an index not constant, which may be computed apart
 * from the object (edge). Reported. */
VALUE
bad_variable_element_read(long i)
{
    struct RStruct *p = NEW_PAIR();
    p->a = Qnil;
    p->b[i] = Qnil;
    rb_ary_new();
    return p->b[i];
}

/* Passes the address of a field to a function, which gets only a pointer
 * into the object (edge). Reported. */
long
bad_field_address_passed(void)
{
    struct RStruct *p = NEW_PAIR();
    p->a = Qnil;
    rb_ary_new();
    return consume(&p->a);
}

/* Reads through a pointer read from a field before the call, pointing into
 * the object or elsewhere (as RSTRING_PTR). Reported. */
VALUE
bad_through_pointer_selected(int c)
{
    struct RStruct *p = NEW_PAIR();
    p->a = Qnil;
    const VALUE *q = c ? &p->a : (const VALUE *)p->b[0];
    rb_ary_new();
    return q[0];
}
