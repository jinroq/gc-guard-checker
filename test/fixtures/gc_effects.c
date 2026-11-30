#include "ruby/ruby.h"
#include <setjmp.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* Whether a call to a function defined in the module may trigger GC is
 * decided from its body and the functions it calls. The helpers write a
 * global so that LLVM does not know them to only read memory. */

void some_unknown_function(void);

int counter;
static void (*volatile hook)(void);

/* Writes memory but calls nothing */
__attribute__((noinline)) static void count(void) { counter++; }

/* Calls only functions that do not trigger GC */
__attribute__((noinline)) static void count_twice(void) { count(); count(); }

/* Calls an external function whose body is unknown */
__attribute__((noinline)) static void call_unknown(void)
{
    counter++;
    some_unknown_function();
}

/* Calls a function that calls an external function */
__attribute__((noinline)) static void call_unknown_indirectly(void)
{
    counter++;
    call_unknown();
}

/* Allocates an object */
__attribute__((noinline)) static void allocate(void)
{
    counter++;
    rb_ary_new();
}

/* Calls through a function pointer */
__attribute__((noinline)) static void call_hook(void)
{
    counter++;
    hook();
}

/* Triggers GC only on the path that raises and never returns */
__attribute__((noinline)) static void raise_if_negative(int n)
{
    counter++;
    if (n < 0)
        rb_raise(rb_eArgError, "negative");
}

/* Calls a library function without a callback */
__attribute__((noinline)) static void copy(char *d, const char *s, size_t n)
{
    memcpy(d, s, n);
    counter++;
}

static int compare(const void *a, const void *b)
{
    some_unknown_function();
    return 0;
}

/* Calls a library function with a callback that triggers GC */
__attribute__((noinline)) static void sort(void *p, size_t n)
{
    counter++;
    qsort(p, n, 1, compare);
}

/* Mutual recursion without GC */
__attribute__((noinline)) static void ping(int n);
__attribute__((noinline)) static void pong(int n)
{
    counter++;
    if (n > 0)
        ping(n - 1);
}
__attribute__((noinline)) static void ping(int n)
{
    counter++;
    if (n > 0)
        pong(n - 1);
}

/* Mutual recursion with GC at the end */
__attribute__((noinline)) static void ping_unknown(int n);
__attribute__((noinline)) static void pong_unknown(int n)
{
    counter++;
    if (n > 0)
        ping_unknown(n - 1);
    else
        some_unknown_function();
}
__attribute__((noinline)) static void ping_unknown(int n)
{
    counter++;
    if (n > 0)
        pong_unknown(n - 1);
}

/* Returns normally after a callee raised, as Ruby's tags do with
 * __builtin_setjmp (EC_PUSH_TAG), so GC on the raising path of the callee
 * counts */
__attribute__((noinline)) static void catch_raise(int n)
{
    void *buf[5];
    counter++;
    if (__builtin_setjmp(buf) == 0)
        raise_if_negative(n);
}

/* The same with setjmp of libc, which itself does not trigger GC */
__attribute__((noinline)) static void catch_raise_libc(int n)
{
    jmp_buf buf;
    counter++;
    if (setjmp(buf) == 0)
        raise_if_negative(n);
}

/* setjmp without a callee that triggers GC */
__attribute__((noinline)) static void setjmp_and_count(void)
{
    jmp_buf buf;
    if (setjmp(buf) == 0)
        count();
}

/* May be replaced by another definition at link time */
__attribute__((weak, noinline)) void count_weak(void) { counter++; }

/* The entry of the GC implementation, which triggers GC whatever its body */
__attribute__((noinline)) void rb_gc_impl_start(void *objspace, bool full_mark,
                                                bool immediate_mark,
                                                bool immediate_sweep,
                                                bool compact)
{
    counter++;
}

VALUE ok_count(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    count();
    return INT2FIX(p[0]);
}

VALUE ok_count_twice(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    count_twice();
    return INT2FIX(p[0]);
}

VALUE bad_call_unknown(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    call_unknown();
    return INT2FIX(p[0]);
}

VALUE bad_call_unknown_indirectly(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    call_unknown_indirectly();
    return INT2FIX(p[0]);
}

VALUE bad_allocate(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    allocate();
    return INT2FIX(p[0]);
}

VALUE bad_call_hook(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    call_hook();
    return INT2FIX(p[0]);
}

VALUE ok_raise_if_negative(VALUE str, int n)
{
    const char *p = RSTRING_PTR(str);
    raise_if_negative(n);
    return INT2FIX(p[0]);
}

VALUE ok_copy(VALUE str, char *d, size_t n)
{
    const char *p = RSTRING_PTR(str);
    copy(d, p, n);
    return INT2FIX(p[0]);
}

VALUE bad_sort(VALUE str, void *q, size_t n)
{
    const char *p = RSTRING_PTR(str);
    sort(q, n);
    return INT2FIX(p[0]);
}

VALUE ok_ping(VALUE str, int n)
{
    const char *p = RSTRING_PTR(str);
    ping(n);
    return INT2FIX(p[0]);
}

VALUE bad_ping_unknown(VALUE str, int n)
{
    const char *p = RSTRING_PTR(str);
    ping_unknown(n);
    return INT2FIX(p[0]);
}

VALUE bad_catch_raise(VALUE str, int n)
{
    const char *p = RSTRING_PTR(str);
    catch_raise(n);
    return INT2FIX(p[0]);
}

VALUE bad_catch_raise_libc(VALUE str, int n)
{
    const char *p = RSTRING_PTR(str);
    catch_raise_libc(n);
    return INT2FIX(p[0]);
}

VALUE ok_setjmp_and_count(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    setjmp_and_count();
    return INT2FIX(p[0]);
}

VALUE bad_count_weak(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    count_weak();
    return INT2FIX(p[0]);
}

VALUE bad_gc_impl_start(VALUE str)
{
    const char *p = RSTRING_PTR(str);
    rb_gc_impl_start(0, true, true, true, false);
    return INT2FIX(p[0]);
}

/* A function that has setjmp and calls a function triggering GC only on the
 * raising path: the raise may come back here and the pointer is used */
__attribute__((noinline)) VALUE bad_setjmp_in_reporting_function(VALUE str, int n)
{
    void *buf[5];
    const char *p = RSTRING_PTR(str);
    if (__builtin_setjmp(buf) == 0)
        raise_if_negative(n);
    return INT2FIX(p[0]);
}
