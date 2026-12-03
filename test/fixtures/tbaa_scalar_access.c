#include "ruby/ruby.h"

/* Values read after rb_ary_new (which may trigger GC) through pointers into
 * them computed before, at indices not constant. The TBAA tag of an access as
 * a scalar (not a field of a struct) has a scalar type node as the base type.
 * A Ruby object is read through its struct (RBasic, RString, ...), so a value
 * read only as scalars is taken as a C pointer passed as a VALUE (an array of
 * arguments to a callback of rb_protect, ...), not a Ruby object. */

/* Reads as unsigned long (VALUE), as the arguments of a callback. Not
 * reported. */
VALUE
ok_read_as_long(VALUE args, long i)
{
    const VALUE *p = (const VALUE *)args + i;
    rb_ary_new();
    return *p;
}

/* Reads as char, of the type node all the others descend from (edge). Not
 * reported. */
VALUE
ok_read_as_char(VALUE arg, long i)
{
    const char *p = (const char *)arg + i;
    rb_ary_new();
    return INT2FIX(*p);
}

/* Reads as a pointer, which clang 21 tags with its own scalar type node
 * (edge). Not reported. */
VALUE
ok_read_as_pointer(VALUE arg, long i)
{
    void *const *p = (void *const *)arg + i;
    rb_ary_new();
    return (VALUE)*p;
}

/* A C struct of a single field, whose type node has the same shape as a
 * scalar type node (boundary). Not reported. */
struct single_field_arg { long len; };

VALUE
ok_c_struct_of_single_field(VALUE arg, long i)
{
    const struct single_field_arg *a = (const struct single_field_arg *)arg + i;
    rb_ary_new();
    return LONG2FIX(a->len);
}

/* Read both as a scalar and as a C struct. Not reported. */
struct callback_arg { const char *ptr; long len; };

VALUE
ok_scalar_and_c_struct(VALUE arg, long i)
{
    const struct callback_arg *a = (const struct callback_arg *)arg + i;
    const long *p = (const long *)arg + i;
    rb_ary_new();
    return LONG2FIX(a->len + *p);
}

/* Read both as a scalar and as a struct of Ruby objects, which tells it is
 * one. Reported. */
VALUE
bad_scalar_and_ruby_object_struct(VALUE obj, long i)
{
    const VALUE *p = (const VALUE *)obj + i;
    VALUE flags = RBASIC(obj)->flags;
    rb_ary_new();
    return *p + flags;
}
