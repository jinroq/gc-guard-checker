#include "ruby/ruby.h"

long bad_callee_in_other_file(VALUE v);
long ok_callee_in_other_file(VALUE v);

long
caller_in_other_file(VALUE obj, VALUE ary)
{
    return bad_callee_in_other_file(rb_obj_as_string(obj)) +
        ok_callee_in_other_file(rb_ary_entry(ary, 0));
}
