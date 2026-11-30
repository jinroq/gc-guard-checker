/* Stands for CRuby's gc.c: its functions are taken to trigger GC whatever
 * their bodies, since the GC itself frees objects without calling anything
 * that is known to trigger GC. */
int gc_counter;

__attribute__((noinline)) void fake_gc_c_entry(void) { gc_counter++; }
