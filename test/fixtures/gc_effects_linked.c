#include "ruby/ruby.h"

void fake_gc_c_entry(void);
void fake_gc_default_entry(void);
void other_count(void);
void other_allocate(void);

/* The bodies of the callees are in other files: once linked, a callee in a
 * file of the GC triggers GC, and one in another file is decided from its
 * body. */

VALUE bad_gc_c(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    fake_gc_c_entry();
    return INT2FIX(p[0]);
}

VALUE bad_gc_default(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    fake_gc_default_entry();
    return INT2FIX(p[0]);
}

VALUE ok_other_count(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    other_count();
    return INT2FIX(p[0]);
}

VALUE bad_other_allocate(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    other_allocate();
    return INT2FIX(p[0]);
}
