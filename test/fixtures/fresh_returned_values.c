#include "ruby/ruby.h"
#include "ruby/st.h"

/* What functions defined in the module return, followed in their bodies for
 * -gc-guard-check-fresh-only. Each function takes a pointer into v, calls
 * rb_ary_new (which may trigger GC) and reads through the pointer, with v no
 * longer on the stack, so all of them are reported without the option. */

struct holder { VALUE s; VALUE t; };
struct holder g_holder;
st_table *g_table;

struct rb_id_table;
int rb_id_table_lookup(struct rb_id_table *tbl, ID id, VALUE *valp);
struct rb_id_table *g_id_table;

void fill(VALUE *v);

/* Returns its argument, or a field of the struct it points to, by the path
 * (as rb_obj_fields returns the object itself or its fields object) */
static VALUE __attribute__((noinline))
self_or_field(VALUE obj, int c)
{
    if (c)
        return obj;
    return ((struct holder *)obj)->s;
}

/* Given an object referred to by a struct. Not reported. */
long
ok_self_or_field_of_existing(struct holder *h, int c)
{
    VALUE v = self_or_field(h->s, c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Given a new string, which it may return. Reported. */
long
bad_self_or_field_of_new_value(int c)
{
    VALUE v = self_or_field(rb_str_new_cstr("x"), c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Returns a field of a global struct, or one of the struct its argument
 * points to */
static VALUE __attribute__((noinline))
global_or_field(const struct holder *h, int c)
{
    if (c)
        return g_holder.s;
    return h->t;
}

/* Not reported: both are referred to from elsewhere */
long
ok_global_or_field(struct holder *h, int c)
{
    VALUE v = global_or_field(h, c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Returns a field, or a new string */
static VALUE __attribute__((noinline))
field_or_new(const struct holder *h, int c)
{
    if (c)
        return h->s;
    return rb_str_new_cstr("x");
}

/* Reported: the new string may be returned */
long
bad_field_or_new(struct holder *h, int c)
{
    VALUE v = field_or_new(h, c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Returns what the caller gives through a pointer, or a field of a global
 * struct */
static VALUE __attribute__((noinline))
first_or_global(const VALUE *argv, int c)
{
    if (c)
        return argv[0];
    return g_holder.s;
}

/* Given argv held by an Array. Not reported. */
long
ok_first_or_global_of_held_array(VALUE ary, int c)
{
    VALUE v = first_or_global(RARRAY_CONST_PTR(ary), c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Given a local array of a new string. Reported. */
long
bad_first_or_global_of_local_array(int c)
{
    VALUE v;
    {
        VALUE args[1] = {rb_str_new_cstr("x")};
        v = first_or_global(args, c);
    }
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The same with the array holding an object referred to by a struct first,
 * and a new string after it. Not reported (boundary: the new string is not
 * read). */
long
ok_first_or_global_of_local_array_first(struct holder *h, int c)
{
    VALUE v;
    {
        VALUE args[2] = {h->s, rb_str_new_cstr("x")};
        v = first_or_global(args, c);
    }
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Writes a new string through its argument and returns it, or a field of a
 * global struct */
static VALUE __attribute__((noinline))
store_new_or_global(VALUE *a, int c)
{
    if (c) {
        a[0] = rb_str_new_cstr("x");
        return a[0];
    }
    return g_holder.s;
}

/* Reported: the function writes the new string it returns */
long
bad_store_new_or_global(struct holder *h, int c)
{
    VALUE v = store_new_or_global(&h->s, c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Returns the value found in a table, through st_lookup writing it to a local
 * variable */
static VALUE __attribute__((noinline))
looked_up(st_data_t key)
{
    VALUE v = Qnil;
    st_lookup(g_table, key, (st_data_t *)&v);
    return v;
}

/* Not reported: what a table has is referred to from there */
long
ok_looked_up(st_data_t key)
{
    VALUE v = looked_up(key);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* The same through rb_id_table_lookup */
static VALUE __attribute__((noinline))
looked_up_by_id(ID id)
{
    VALUE v = Qnil;
    rb_id_table_lookup(g_id_table, id, &v);
    return v;
}

long
ok_looked_up_by_id(ID id)
{
    VALUE v = looked_up_by_id(id);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Returns what an unknown function writes to a local variable */
static VALUE __attribute__((noinline))
filled(void)
{
    VALUE v = Qnil;
    fill(&v);
    return v;
}

/* Reported (boundary): the function may write a new object */
long
bad_filled(void)
{
    VALUE v = filled();
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* st_lookup in the function itself, in a block. Not reported. */
long
ok_looked_up_in_block(st_data_t key)
{
    const char *p;
    {
        VALUE v = Qnil;
        st_lookup(g_table, key, (st_data_t *)&v);
        p = RSTRING_PTR(v);
    }
    rb_ary_new();
    return p[0];
}

/* Calls self_or_field, returning what it returns */
static VALUE __attribute__((noinline))
self_or_field_2(VALUE obj, int c)
{
    return self_or_field(obj, c + 1);
}

/* Not reported: followed through two functions */
long
ok_self_or_field_through_two(struct holder *h, int c)
{
    VALUE v = self_or_field_2(h->s, c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Reported: the same given a new string */
long
bad_self_or_field_through_two(int c)
{
    VALUE v = self_or_field_2(rb_str_new_cstr("x"), c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Calls itself n times, then returns a field of the struct obj points to,
 * or obj by the path */
static VALUE __attribute__((noinline))
recursive_field(VALUE obj, int n)
{
    if (n > 0)
        return recursive_field(obj, n - 1);
    if (n < -1)
        return obj;
    return ((struct holder *)obj)->s;
}

/* Not reported (boundary: the recursion is followed to its end) */
long
ok_recursive_field(struct holder *h, int n)
{
    VALUE v = recursive_field(h->s, n);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Reported: the same given a new string */
long
bad_recursive_field(int n)
{
    VALUE v = recursive_field(rb_str_new_cstr("x"), n);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

/* Given its argument, which the callers pass down a chain longer than
 * followed from an object referred to by a struct. Not reported (boundary:
 * the limit reached in the callers is not taken as a new object made by the
 * function followed). */
static long __attribute__((noinline))
ok_self_or_field_of_deep_argument(VALUE x, int c)
{
    VALUE v = self_or_field(x, c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

static long __attribute__((noinline))
deep1(VALUE x, int c)
{
    return ok_self_or_field_of_deep_argument(x, c);
}

static long __attribute__((noinline))
deep2(VALUE x, int c)
{
    return deep1(x, c);
}

static long __attribute__((noinline))
deep3(VALUE x, int c)
{
    return deep2(x, c);
}

static long __attribute__((noinline))
deep4(VALUE x, int c)
{
    return deep3(x, c);
}

long
caller_of_deep_chain(struct holder *h, int c)
{
    return deep4(h->s, c);
}

/* Returns its argument, or a field of a global struct */
static VALUE __attribute__((noinline))
self_or_global(VALUE x, int c)
{
    if (c)
        return x;
    return g_holder.s;
}

/* Returns what self_or_field returns given what self_or_global returns */
static VALUE __attribute__((noinline))
nested_getters(VALUE x, int c)
{
    return self_or_field(self_or_global(x, c), c + 1);
}

/* Given an object referred to by a struct, which is found only beyond the
 * depth limit, inside the body followed. Reported (boundary: the value is
 * then taken as possibly new). */
long
bad_nested_getters_beyond_limit(struct holder *h, int c)
{
    VALUE v = nested_getters(h->s, c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

VALUE *g_sink;

/* Calls itself given a new string, which it may return, or returns a field
 * of a global struct (the store after the call, to where the GC does not
 * look, keeps it a call) */
static VALUE __attribute__((noinline))
recursive_given_new(VALUE x, int n)
{
    if (n > 0) {
        VALUE r = recursive_given_new(rb_str_new_cstr("x"), n - 3);
        *g_sink = r;
        return r;
    }
    if (n < -1)
        return x;
    return g_holder.s;
}

/* Reported: only the call in the recursion passes the new string */
long
bad_recursive_given_new(struct holder *h, int n)
{
    VALUE v = recursive_given_new(h->s, n);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}

void escape(VALUE *args);

/* Returns an element of what the caller gives, or of a local array of a new
 * string, through an address chosen between them */
static VALUE __attribute__((noinline))
nth_of_argv_or_local(const VALUE *argv, long i, int c)
{
    VALUE tmp[2];
    tmp[0] = rb_str_new_cstr("x");
    tmp[1] = Qnil;
    escape(tmp);
    const VALUE *p = c ? argv : tmp;
    return p[i];
}

/* Reported: the element may be the new string */
long
bad_nth_of_argv_or_local(VALUE ary, long i, int c)
{
    VALUE v = nth_of_argv_or_local(RARRAY_CONST_PTR(ary), i, c);
    const char *p = RSTRING_PTR(v);
    rb_ary_new();
    return p[0];
}
