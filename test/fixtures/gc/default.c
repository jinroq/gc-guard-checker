/* Stands for CRuby's gc/default/default.c, included into gc.c */
extern int gc_counter;

__attribute__((noinline)) void fake_gc_default_entry(void) { gc_counter++; }
