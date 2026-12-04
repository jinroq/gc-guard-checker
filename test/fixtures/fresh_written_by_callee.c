#include "ruby/ruby.h"

/* New strings given to functions defined in the module, which write them,
 * or not, to where the GC finds them on every path to their return (as
 * ibf_load_object gives the object it loads to pinned_list_store, which
 * writes it into the list of the load by RB_OBJ_WRITE), for
 * -gc-guard-check-fresh-only. Each function reads through a pointer into
 * the string after rb_ary_new (which may trigger GC), with the string itself
 * no longer on the stack, so all of them are reported without the option. */

VALUE g_value;
VALUE g_list;
ID g_id;
int g_levels;

#define READ_AFTER_GC(v) \
    const char *p = RSTRING_PTR(v); \
    rb_ary_new(); \
    return p[0]

/* Writes v into the list by RB_OBJ_WRITE (as pinned_list_store) */
static void __attribute__((noinline))
list_store(VALUE list, VALUE v)
{
    RB_OBJ_WRITE(list, &((VALUE *)DATA_PTR(list))[0], v);
}

/* Not reported: the list is not new */
long
ok_written_into_list_by_callee(void)
{
    VALUE v = rb_str_new_cstr("x");
    list_store(g_list, v);
    READ_AFTER_GC(v);
}

/* Writes v to a global variable */
static void __attribute__((noinline))
store_global(VALUE v)
{
    g_value = v;
}

/* Sets v as an instance variable of what is in a global variable, through
 * another function writing it */
static void __attribute__((noinline))
set_ivar_through_callee(VALUE v)
{
    rb_ivar_set(g_value, g_id, v);
    store_global(v);
}

/* Not reported */
long
ok_written_to_global_by_callee(void)
{
    VALUE v = rb_str_new_cstr("x");
    store_global(v);
    READ_AFTER_GC(v);
}

/* Not reported */
long
ok_written_by_callee_of_callee(void)
{
    VALUE v = rb_str_new_cstr("x");
    set_ivar_through_callee(v);
    READ_AFTER_GC(v);
}

/* Writes v on one path only */
static void __attribute__((noinline))
store_global_if(VALUE v, int c)
{
    if (c)
        g_value = v;
}

/* Reported (edge) */
long
bad_written_by_callee_on_one_path(int c)
{
    VALUE v = rb_str_new_cstr("x");
    store_global_if(v, c);
    READ_AFTER_GC(v);
}

/* Writes v into a new list, itself referred to from nowhere: the owner, an
 * argument, is new as a caller passes a new object. Reported. */
long
bad_written_into_new_list_by_callee(void)
{
    VALUE v = rb_str_new_cstr("x");
    list_store(rb_obj_alloc(rb_cObject), v);
    READ_AFTER_GC(v);
}

/* Writes v to where its argument points, which may be the stack of the
 * caller */
static void __attribute__((noinline))
store_through(VALUE *p, VALUE v)
{
    *p = v;
}

/* Reported (edge: memory a callee is given does not count) */
long
bad_written_through_argument_by_callee(VALUE *out)
{
    VALUE v = rb_str_new_cstr("x");
    store_through(out, v);
    READ_AFTER_GC(v);
}

/* Writes v only when the recursion ends, counting the levels after each
 * call back (so that the recursion is not made a loop) */
static void __attribute__((noinline))
store_global_recursively(VALUE v, int n)
{
    if (n > 0) {
        store_global_recursively(v, n - 1);
        g_levels++;
    }
    else {
        g_value = v;
    }
}

/* Reported (edge: a call back to the function being looked at is not taken
 * to write) */
long
bad_written_by_recursive_callee(int n)
{
    VALUE v = rb_str_new_cstr("x");
    store_global_recursively(v, n);
    READ_AFTER_GC(v);
}
