#include "ruby/ruby.h"
#include <stddef.h>

/* GMP allocates with the functions set by mp_set_memory_functions, which
 * CRuby does not set, so they are malloc and friends, and GMP does not call
 * back into Ruby: the functions of its integer, rational and low-level
 * layers do not trigger GC. Declared here without gmp.h. */

typedef struct { int a, s; void *d; } mpz_struct;
void __gmpz_init(mpz_struct *);
void __gmpz_import(mpz_struct *, size_t, int, size_t, int, size_t, const void *);
void __gmpq_canonicalize(void *);
unsigned long __gmpn_add_n(unsigned long *, const unsigned long *, const unsigned long *, long);
/* Other names starting alike */
int __gmp_sprintf(char *, const char *, ...);
void __gmpzimport(void);
void gmpz_import(void);

VALUE ok_gmpz(VALUE big, mpz_struct *z, size_t n)
{
    const char *p = RSTRING_PTR(big);
    __gmpz_init(z);
    __gmpz_import(z, n, -1, 8, 0, 0, p);
    return INT2FIX(p[0]);
}

VALUE ok_gmpq(VALUE str, void *q)
{
    const char *p = RSTRING_PTR(str);
    __gmpq_canonicalize(q);
    return INT2FIX(p[0]);
}

VALUE ok_gmpn(VALUE str, unsigned long *r, const unsigned long *a, long n)
{
    const char *p = RSTRING_PTR(str);
    __gmpn_add_n(r, a, a, n);
    return INT2FIX(p[0]);
}

VALUE bad_gmp_formatted_output(VALUE str, char *buf)
{
    const char *p = RSTRING_PTR(str);
    __gmp_sprintf(buf, "%d", 1);
    return INT2FIX(p[0]);
}

VALUE bad_no_underscore_after_prefix(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    __gmpzimport();
    return INT2FIX(p[0]);
}

VALUE bad_no_leading_underscores(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    gmpz_import();
    return INT2FIX(p[0]);
}
