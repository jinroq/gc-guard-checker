#include "ruby/ruby.h"

/* Whether the argument of bad_callee_of_long_chain is kept alive is decided
 * from its callers, in turn from theirs: the first caller is at the end of a
 * chain of 100 functions passing their arguments, more than the analysis
 * keeps for functions before it grows its tables, and keeps the value, so
 * the second caller is checked then. It does not keep the value, and its
 * callers are not known. Reported. */
static long __attribute__((noinline))
bad_callee_of_long_chain(VALUE v)
{
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Defined before f0, so that its call comes after the one in f0 among the
 * uses of the callee */
long
second_caller(VALUE x)
{
    return bad_callee_of_long_chain(x);
}

static long __attribute__((noinline))
f0(VALUE x)
{
    return bad_callee_of_long_chain(x);
}

#define LINK(n, m) \
    static long __attribute__((noinline)) f##n(VALUE x) { return f##m(x) + n; }
#define LINK10(t, p) \
    LINK(t##0, p##9) LINK(t##1, t##0) LINK(t##2, t##1) LINK(t##3, t##2) \
    LINK(t##4, t##3) LINK(t##5, t##4) LINK(t##6, t##5) LINK(t##7, t##6) \
    LINK(t##8, t##7) LINK(t##9, t##8)

LINK(1, 0) LINK(2, 1) LINK(3, 2) LINK(4, 3) LINK(5, 4) LINK(6, 5) LINK(7, 6)
LINK(8, 7) LINK(9, 8)
LINK10(1, ) LINK10(2, 1) LINK10(3, 2) LINK10(4, 3) LINK10(5, 4)
LINK10(6, 5) LINK10(7, 6) LINK10(8, 7) LINK10(9, 8)

/* Uses x after the call, so keeps it alive across the chain */
long
end_of_chain(VALUE x)
{
    long r = f99(x);
    return r + RSTRING_LEN(x);
}
