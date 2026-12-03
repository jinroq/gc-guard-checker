#include "ruby/ruby.h"
#include <stddef.h>

/* ruby/openssl does not set the memory functions of OpenSSL, so it allocates
 * with malloc, and it registers ex_data indices without callbacks: OpenSSL
 * calls back into Ruby only through the callbacks set (verification, the
 * handshake, the generation of keys, the password of PEM, ...). The
 * functions known not to call them do not trigger GC. Declared here without
 * the headers of OpenSSL. */

int BN_add(void *r, const void *a, const void *b);
int ASN1_STRING_set(void *str, const void *data, int len);
int EC_POINT_is_at_infinity(const void *group, const void *point);
int EVP_PKEY_CTX_set1_hkdf_salt(void *ctx, const unsigned char *salt, int len);
int EVP_PKEY_CTX_add1_hkdf_info(void *ctx, const unsigned char *info, int len);
int SSL_CTX_set_alpn_protos(void *ctx, const unsigned char *protos, unsigned len);
void SSL_CTX_set_keylog_callback(void *ctx, void (*cb)(const void *, const char *));
void *X509_STORE_CTX_get0_chain(const void *ctx);
void *X509_STORE_CTX_get1_chain(const void *ctx);
void *TS_REQ_get_policy_id(void *req);
int X509_up_ref(void *x);
void *X509_REVOKED_dup(const void *r);
int X509_cmp(const void *a, const void *b);
/* Calling back through the callbacks set or given */
int BN_generate_prime_ex(void *ret, int bits, int safe, const void *add, const void *rem, void *cb);
int BN_is_prime_ex(const void *p, int checks, void *ctx, void *cb);
int BN_check_prime(const void *p, void *ctx, void *cb);
int X509_verify_cert(void *ctx);
int SSL_connect(void *ssl);
int EVP_PKEY_keygen(void *ctx, void **ppkey);
void *PEM_read_bio_PrivateKey(void *bp, void **x, void *cb, void *u);
/* Other names alike */
void *my_get0_chain(const void *ctx);
int BNcmp(const void *a, const void *b);

#define CALLING(name, call) \
    VALUE name(VALUE str, void *a, void *b) \
    { \
        const char *p = RSTRING_PTR(str); \
        call; \
        return INT2FIX(p[0]); \
    }

CALLING(ok_bn, BN_add(a, b, b))
CALLING(ok_asn1_string, ASN1_STRING_set(a, b, 1))
CALLING(ok_ec_point, EC_POINT_is_at_infinity(a, b))
CALLING(ok_pkey_ctx_set1, EVP_PKEY_CTX_set1_hkdf_salt(a, b, 1))
CALLING(ok_pkey_ctx_add1, EVP_PKEY_CTX_add1_hkdf_info(a, b, 1))
CALLING(ok_ssl_ctx_set, SSL_CTX_set_alpn_protos(a, b, 1))
CALLING(ok_get0, X509_STORE_CTX_get0_chain(a))
CALLING(ok_get1, X509_STORE_CTX_get1_chain(a))
CALLING(ok_get, TS_REQ_get_policy_id(a))
CALLING(ok_up_ref, X509_up_ref(a))
CALLING(ok_dup, X509_REVOKED_dup(a))
CALLING(ok_cmp, X509_cmp(a, b))
CALLING(bad_bn_generate_prime, BN_generate_prime_ex(a, 1, 0, 0, 0, b))
CALLING(bad_bn_is_prime, BN_is_prime_ex(a, 1, 0, b))
CALLING(bad_bn_check_prime, BN_check_prime(a, 0, b))
CALLING(bad_verify_cert, X509_verify_cert(a))
CALLING(bad_ssl_connect, SSL_connect(a))
CALLING(bad_pkey_keygen, EVP_PKEY_keygen(a, b))
CALLING(bad_pem_read, PEM_read_bio_PrivateKey(a, 0, b, 0))
CALLING(bad_no_openssl_prefix, my_get0_chain(a))
CALLING(bad_no_underscore_after_prefix, BNcmp(a, b))

/* Allocates an object, when called back */
static void
keylog_cb(const void *ssl, const char *line)
{
    rb_ary_new();
}

/* Setting the callback does not call it */
CALLING(ok_ssl_ctx_set_callback, SSL_CTX_set_keylog_callback(a, keylog_cb))

/* Makes an Array of what the stack points to, allocating before reading it
 * (as ossl_x509_sk2ary) */
static VALUE __attribute__((noinline))
sk2ary(const void *sk)
{
    VALUE ary = rb_ary_new();
    rb_ary_push(ary, INT2FIX(*(const char *)sk));
    return ary;
}

/* A *_get0_* function returns a pointer into what its argument points to:
 * given to a function allocating before reading it. Reported. */
VALUE
bad_get0_given_to_allocating(VALUE str)
{
    return sk2ary(X509_STORE_CTX_get0_chain(RSTRING_PTR(str)));
}

/* A *_get1_* function returns a new reference, owned by the caller. Not
 * reported (boundary). */
VALUE
ok_get1_given_to_allocating(VALUE str)
{
    return sk2ary(X509_STORE_CTX_get1_chain(RSTRING_PTR(str)));
}

const void *g_elem;
const void *g_seen;

/* Named like an accessor, not of OpenSSL, returning a pointer elsewhere */
static const void *__attribute__((noinline))
my_get0_elem(const void *p)
{
    g_seen = p;
    return g_elem;
}

/* Not reported: the pointer returned is not taken as into what the argument
 * points to (edge) */
VALUE
ok_other_get0_given_to_allocating(VALUE str)
{
    return sk2ary(my_get0_elem(RSTRING_PTR(str)));
}

/* Named as a function of OpenSSL, but defined here, allocating */
static int __attribute__((noinline))
BN_add_allocating(const void *a, const void *b)
{
    rb_ary_new();
    return a == b;
}

/* Reported: the body decides (edge) */
CALLING(bad_openssl_named_with_body, BN_add_allocating(a, b))
