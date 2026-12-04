#include "ruby/ruby.h"

/* New strings made by functions defined in the module, written or not to
 * where the GC finds them before they are returned, or before they are
 * merged with values not new, for -gc-guard-check-fresh-only. Each function
 * reads through a pointer into the string after rb_ary_new (which may
 * trigger GC), with the string itself no longer on the stack, so all of them
 * are reported without the option. */

VALUE g_value;
VALUE g_cache;
ID g_id;

void rb_vm_register_global_object(VALUE obj);

#define READ_AFTER_GC(v) \
    const char *p = RSTRING_PTR(v); \
    rb_ary_new(); \
    return p[0]

/* Registers the new string before returning it */
static VALUE __attribute__((noinline))
new_registered(void)
{
    VALUE v = rb_str_new_cstr("x");
    rb_vm_register_global_object(v);
    return v;
}

/* Not reported */
long
ok_returned_registered(void)
{
    READ_AFTER_GC(new_registered());
}

/* Writes the new string to a global variable before returning it */
static VALUE __attribute__((noinline))
new_stored_in_global(void)
{
    VALUE v = rb_str_new_cstr("x");
    g_value = v;
    return v;
}

/* Not reported */
long
ok_returned_stored_in_global(void)
{
    READ_AFTER_GC(new_stored_in_global());
}

/* Returns the string cached in a global variable, or a new one put there
 * and registered, unless another Ractor put one first, which it then
 * returns (as power_cache_get_power) */
static VALUE __attribute__((noinline))
cached_or_new_registered(void)
{
    VALUE v = __atomic_load_n(&g_cache, __ATOMIC_ACQUIRE);
    if (!v) {
        VALUE n = rb_str_new_cstr("x");
        VALUE old = 0;
        if (__atomic_compare_exchange_n(&g_cache, &old, n, 0, __ATOMIC_RELEASE,
                                        __ATOMIC_ACQUIRE)) {
            rb_vm_register_global_object(n);
            v = n;
        }
        else {
            v = old;
        }
    }
    return v;
}

/* Not reported: the new string is registered on the path it is returned
 * on */
long
ok_returned_cached_or_new_registered(void)
{
    READ_AFTER_GC(cached_or_new_registered());
}

/* Not reported: the same, merged in the caller itself */
long
ok_registered_before_merged(int c)
{
    VALUE v;
    if (c) {
        v = rb_str_new_cstr("x");
        rb_vm_register_global_object(v);
    }
    else {
        v = g_value;
    }
    READ_AFTER_GC(v);
}

/* Registers the new string on one path only */
static VALUE __attribute__((noinline))
new_registered_on_one_path(int c)
{
    VALUE v = rb_str_new_cstr("x");
    if (c)
        rb_vm_register_global_object(v);
    return v;
}

/* Reported (edge) */
long
bad_returned_registered_on_one_path(int c)
{
    READ_AFTER_GC(new_registered_on_one_path(c));
}

/* Returns one of two new strings, only one of which is registered */
static VALUE __attribute__((noinline))
registered_or_new(int c)
{
    VALUE v;
    if (c) {
        v = rb_str_new_cstr("x");
        rb_vm_register_global_object(v);
    }
    else {
        v = rb_str_new_cstr("y");
    }
    return v;
}

/* Reported (edge) */
long
bad_returned_registered_or_new(int c)
{
    READ_AFTER_GC(registered_or_new(c));
}

/* Sets the new string as an instance variable of a new object, itself
 * referred to from nowhere, before returning it */
static VALUE __attribute__((noinline))
new_set_as_ivar_of_new_object(void)
{
    VALUE v = rb_str_new_cstr("x");
    rb_ivar_set(rb_obj_alloc(rb_cObject), g_id, v);
    return v;
}

/* Reported */
long
bad_returned_set_as_ivar_of_new_object(void)
{
    READ_AFTER_GC(new_set_as_ivar_of_new_object());
}

/* Sets each new string as an instance variable of the one made before, the
 * first of which is referred to from nowhere: whether the owner is new
 * depends on whether the string is written, through the phi of the loop
 * (edge: the owner is judged without looking for writes). Reported. */
long
bad_set_as_ivar_of_previous_in_loop(int n)
{
    VALUE v = rb_str_new_cstr("x");
    for (int i = 0; i < n; i++) {
        VALUE w = rb_str_new_cstr("y");
        rb_ivar_set(v, g_id, w);
        v = w;
    }
    READ_AFTER_GC(v);
}
