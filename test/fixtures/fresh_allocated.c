#include "ruby/ruby.h"

/* Functions returning new objects whose bodies are in the module, for
 * -gc-guard-check-fresh-only, linked with gc.c. Each function takes a pointer
 * into v, calls rb_ary_new (which may trigger GC) and reads through the
 * pointer, with v no longer on the stack, so all of them are reported without
 * the option. */

VALUE fake_gc_new_obj(void);

VALUE g_value;

/* Returns a new object from the GC, or a global variable */
static VALUE __attribute__((noinline))
new_or_global(int c)
{
    if (c)
        return fake_gc_new_obj();
    return g_value;
}

/* Reported: the body of the GC is not followed, its object being new */
long
bad_new_or_global(int c)
{
    VALUE v = new_or_global(c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Stands for the entry of a GC built separately, found by its name: what
 * it returns is read from its memory */
unsigned long *impl_freelist;

__attribute__((noinline)) unsigned long
rb_gc_impl_new_obj(void)
{
    return *impl_freelist++;
}

/* Returns a new object from that GC, or a global variable */
static VALUE __attribute__((noinline))
impl_new_or_global(int c)
{
    if (c)
        return rb_gc_impl_new_obj();
    return g_value;
}

/* Reported */
long
bad_impl_new_or_global(int c)
{
    VALUE v = impl_new_or_global(c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Stand for the VM running Ruby code (vm_exec, named rb_vm_exec by a macro,
 * and its loop): what they return is read from the stack of the VM, above
 * its top by then */
VALUE *vm_stack_top;

static VALUE __attribute__((noinline))
rb_vm_exec(int c)
{
    return vm_stack_top[c];
}

static VALUE __attribute__((noinline))
vm_exec_core(int c)
{
    return vm_stack_top[c + 1];
}

/* Return what Ruby code returns, or a global variable */
static VALUE __attribute__((noinline))
result_or_global(int c)
{
    if (c)
        return rb_vm_exec(c);
    return g_value;
}

static VALUE __attribute__((noinline))
loop_result_or_global(int c)
{
    if (c)
        return vm_exec_core(c);
    return g_value;
}

/* Reported: the result of Ruby code may be a new object */
long
bad_result_or_global(int c)
{
    VALUE v = result_or_global(c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

long
bad_loop_result_or_global(int c)
{
    VALUE v = loop_result_or_global(c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Returns a field of a global struct or a global variable. Not reported. */
struct holder { VALUE s; };
struct holder g_holder;

static VALUE __attribute__((noinline))
field_or_global(int c)
{
    if (c)
        return g_holder.s;
    return g_value;
}

long
ok_field_or_global(int c)
{
    VALUE v = field_or_global(c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}
