#include "ruby/ruby.h"
#include "ruby/encoding.h"

/* The functions of an encoding (rb_encoding, OnigEncodingTypeST) are C
 * functions in enc/ that do not call back into Ruby, so the calls through
 * them do not trigger GC, except apply_all_case_fold, which calls the
 * callback it receives. */

/* The first field */
VALUE ok_precise_mbc_enc_len(VALUE str, rb_encoding *enc)
{
    const char *p = RSTRING_PTR(str);
    int n = enc->precise_mbc_enc_len((const UChar *)p, (const UChar *)p + 1, enc);
    return INT2FIX(p[n]);
}

VALUE ok_left_adjust_char_head(VALUE str, rb_encoding *enc)
{
    const char *p = RSTRING_PTR(str);
    UChar *h = enc->left_adjust_char_head((const UChar *)p, (const UChar *)p + 1,
                                          (const UChar *)p + 2, enc);
    return INT2FIX(p[0] + (h != 0));
}

/* The last function field */
VALUE ok_case_map(VALUE str, rb_encoding *enc, OnigCaseFoldType *flags, UChar *to)
{
    const char *p = RSTRING_PTR(str);
    const UChar *s = (const UChar *)p;
    int n = enc->case_map(flags, &s, s + 1, to, to + 8, enc);
    return INT2FIX(p[n]);
}

VALUE bad_apply_all_case_fold(VALUE str, rb_encoding *enc, OnigApplyAllCaseFoldFunc f)
{
    const char *p = RSTRING_PTR(str);
    int n = enc->apply_all_case_fold(0, f, 0, enc);
    return INT2FIX(p[n]);
}

/* As many fields as an encoding has */
struct other_functions {
    int (*precise_mbc_enc_len)(const UChar *, const UChar *, rb_encoding *);
    void (*f1)(void), (*f2)(void), (*f3)(void), (*f4)(void), (*f5)(void);
    void (*f6)(void), (*f7)(void), (*f8)(void), (*f9)(void), (*f10)(void);
    void (*f11)(void), (*f12)(void), (*f13)(void), (*f14)(void), (*f15)(void);
};

/* A function pointer in another struct */
VALUE bad_other_struct(VALUE str, struct other_functions *o, rb_encoding *enc)
{
    const char *p = RSTRING_PTR(str);
    int n = o->precise_mbc_enc_len((const UChar *)p, (const UChar *)p + 1, enc);
    return INT2FIX(p[n]);
}
