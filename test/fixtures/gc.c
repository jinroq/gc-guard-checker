/* Stands for CRuby's gc.c: its functions are taken to trigger GC whatever
 * their bodies, since the GC itself frees objects without calling anything
 * that is known to trigger GC. */
int gc_counter;

__attribute__((noinline)) void fake_gc_c_entry(void) { gc_counter++; }

/* Stands for the allocation of an object: what it returns is read from
 * memory of the GC (a free list), which does not make it referred to from
 * elsewhere */
unsigned long *fake_freelist;

__attribute__((noinline)) unsigned long
fake_gc_new_obj(void)
{
    unsigned long v = *fake_freelist;
    fake_freelist++;
    gc_counter++;
    return v;
}
