#include "ruby/ruby.h"

/* New strings written, before rb_ary_new (which may trigger GC), to where
 * the GC finds them, or not, for -gc-guard-check-fresh-only. Each function
 * reads through a pointer into the string after the call, with the string
 * itself no longer on the stack, so all of them are reported without the
 * option. */

struct holder { VALUE s; VALUE t; };

VALUE g_value;
ID g_id;

void rb_vm_register_global_object(VALUE obj);
void escape(void *p);

/* Written to a global variable. Not reported. */
long
ok_stored_in_global(void)
{
    VALUE v = rb_str_new_cstr("x");
    g_value = v;
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The same with an atomic store (as rbimpl_atomic_value_store) */
long
ok_stored_atomically_in_global(void)
{
    VALUE v = rb_str_new_cstr("x");
    __atomic_store_n(&g_value, v, __ATOMIC_SEQ_CST);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Made and written to a global variable on one path, where the pointer read
 * after is into it rather than into a string a struct refers to (as the tree
 * of const_path.c grows). Not reported: the new string is written on every
 * path it is made on. */
long
ok_made_and_stored_in_global_on_one_path(struct holder *h, int c)
{
    const char *p = RSTRING_PTR(h->s);
    if (c) {
        VALUE v = rb_str_new_cstr("x");
        g_value = v;
        p = RSTRING_PTR(v);
    }
    rb_ary_new();
    return p[0];
}

/* Given a new string by the only caller, and writing it to a global
 * variable first. Not reported (boundary: the store is the first
 * instruction). */
static long __attribute__((noinline))
ok_given_and_stored_in_global(VALUE v)
{
    g_value = v;
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
caller_giving_new_string(void)
{
    return ok_given_and_stored_in_global(rb_str_new_cstr("x"));
}

/* Written to what the caller gives. Not reported. */
long
ok_stored_through_argument(VALUE *out)
{
    VALUE v = rb_str_new_cstr("x");
    *out = v;
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Written to a field of an object given by RB_OBJ_WRITE, which calls
 * rb_gc_writebarrier after the store. Not reported. */
long
ok_written_to_field(VALUE obj)
{
    VALUE v = rb_str_new_cstr("x");
    RB_OBJ_WRITE(obj, &((struct holder *)obj)->s, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Set as an instance variable of an object given. Not reported. */
long
ok_set_as_ivar(VALUE self)
{
    VALUE v = rb_str_new_cstr("x");
    rb_ivar_set(self, g_id, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
ok_set_as_iv(VALUE self)
{
    VALUE v = rb_str_new_cstr("x");
    rb_iv_set(self, "@x", v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Put in a Hash as a key, and as a value. Not reported. */
long
ok_put_as_key(VALUE hash)
{
    VALUE v = rb_str_new_cstr("x");
    rb_hash_aset(hash, v, Qtrue);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
ok_put_as_value(VALUE hash)
{
    VALUE v = rb_str_new_cstr("x");
    rb_hash_aset(hash, Qtrue, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Put in an Array given. Not reported. */
long
ok_pushed(VALUE ary)
{
    VALUE v = rb_str_new_cstr("x");
    rb_ary_push(ary, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
ok_stored_in_array(VALUE ary)
{
    VALUE v = rb_str_new_cstr("x");
    rb_ary_store(ary, 0, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Set as a constant of a class given. Not reported. */
long
ok_set_as_constant(VALUE klass)
{
    VALUE v = rb_str_new_cstr("x");
    rb_const_set(klass, g_id, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Registered as marked forever. Not reported. */
long
ok_registered(void)
{
    VALUE v = rb_str_new_cstr("x");
    rb_gc_register_mark_object(v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
ok_registered_as_global_object(void)
{
    VALUE v = rb_str_new_cstr("x");
    rb_vm_register_global_object(v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Written to memory from malloc, which the GC does not look into.
 * Reported. */
long
bad_stored_in_malloced(void)
{
    struct holder *h = ruby_xmalloc(sizeof(*h));
    VALUE v = rb_str_new_cstr("x");
    h->s = v;
    escape(h);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Written to a global variable on one path only. Reported. */
long
bad_stored_in_global_on_one_path(int c)
{
    VALUE v = rb_str_new_cstr("x");
    if (c)
        g_value = v;
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Written to a field of a new object, itself referred to from nowhere.
 * Reported. */
long
bad_written_to_field_of_new_object(void)
{
    VALUE obj = rb_obj_alloc(rb_cObject);
    VALUE v = rb_str_new_cstr("x");
    RB_OBJ_WRITE(obj, &((struct holder *)obj)->s, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Set as an instance variable of a new object. Reported. */
long
bad_set_as_ivar_of_new_object(void)
{
    VALUE v = rb_str_new_cstr("x");
    rb_ivar_set(rb_obj_alloc(rb_cObject), g_id, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The same, the new object being given by the only caller */
static long __attribute__((noinline))
bad_set_as_ivar_of_given(VALUE obj)
{
    VALUE v = rb_str_new_cstr("x");
    rb_ivar_set(obj, g_id, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
caller_giving_new_object(void)
{
    return bad_set_as_ivar_of_given(rb_obj_alloc(rb_cObject));
}

/* rb_gc_writebarrier without the store. Reported (edge: the write barrier
 * alone does not write it). */
long
bad_write_barrier_only(VALUE obj)
{
    VALUE v = rb_str_new_cstr("x");
    rb_gc_writebarrier(obj, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The same with a store into the string itself (its first word), not of it.
 * Reported (edge). */
long
bad_stored_into_with_write_barrier(VALUE obj)
{
    VALUE v = rb_str_new_cstr("x");
    ((struct holder *)v)->s = Qnil;
    rb_gc_writebarrier(obj, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The write barrier on one path only, before a store to memory from malloc,
 * which the GC does not look into. Reported (edge: the write barrier is not
 * of the store). */
long
bad_write_barrier_before_store_on_one_path(VALUE obj, int c)
{
    VALUE v = rb_str_new_cstr("x");
    if (c)
        rb_gc_writebarrier(obj, v);
    VALUE *m = malloc(sizeof(VALUE));
    escape(m);
    *m = v;
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Stored to a field of a struct on the stack (not at its start), with a
 * write barrier after. Reported (edge: a store to the stack does not count,
 * its stores not being tracked). */
long
bad_stored_to_stack_with_write_barrier(VALUE obj)
{
    struct holder h;
    escape(&h);
    VALUE v = rb_str_new_cstr("x");
    h.t = v;
    rb_gc_writebarrier(obj, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    long c = p[0];
    escape(&h);
    return c;
}

/* Stored to a field of a struct on the stack or of the object, chosen by c,
 * with a write barrier after. Reported (edge: an address on the stack on one
 * path only counts as the stack). */
long
bad_stored_to_stack_or_object_with_write_barrier(VALUE obj, int c)
{
    struct holder h;
    escape(&h);
    VALUE v = rb_str_new_cstr("x");
    VALUE *slot = c ? &h.t : &((struct holder *)obj)->t;
    *slot = v;
    rb_gc_writebarrier(obj, v);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    long r = p[0];
    escape(&h);
    return r;
}
