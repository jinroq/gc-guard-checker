#include "ruby/ruby.h"

/* Callees in another file than their callers in gc_effects_linked.c */
int other_counter;

__attribute__((noinline)) void other_count(void) { other_counter++; }

__attribute__((noinline)) void other_allocate(void)
{
    other_counter++;
    rb_ary_new();
}
