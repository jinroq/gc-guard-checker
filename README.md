# gc-guard-checker

An LLVM pass that looks for missing `RB_GC_GUARD` in C code using the CRuby
API, such as CRuby itself and its C extensions.

CRuby's GC scans the machine stack and registers conservatively. When a C
function takes a pointer into an object, such as `RSTRING_PTR(str)`, and then
stops using `str` itself, the compiler may drop `str` from registers and the
stack. If GC runs before the pointer is used again, `str` can be collected (or
moved by compaction) and the pointer dangles. `RB_GC_GUARD(str)` after the last
use of the pointer prevents this.

```c
VALUE tmp = rb_obj_as_string(obj);
const char *p = RSTRING_PTR(tmp);
VALUE ary = rb_ary_new();   /* may trigger GC: tmp is no longer used ... */
use(p[0]);                  /* ... so p may point to freed memory */
```

## How it works

The pass runs on optimized LLVM IR (`clang -O2`). For each `VALUE` `v` that is
converted to a pointer (`inttoptr`), it collects the pointers derived from it
(through GEPs, phis, selects and loads of pointers, which covers
`RSTRING_PTR`, `RARRAY_CONST_PTR`, `RTYPEDDATA_GET_DATA`, ..., and the
`*_get0_*` functions of OpenSSL, which return a pointer into what their
argument points to without a new reference, as `X509_STORE_CTX_get0_chain`).
It reports `v`
when there is a path

    derived pointer is taken -> call that may trigger GC (C) -> access through the pointer

and `v` is not live at C. An access is a load or store through the pointer, or
a call that receives the pointer: `rb_str_new(RSTRING_PTR(tmp), len)` is
reported when `tmp` is dead, since `rb_str_new` allocates before copying.

A load or store at a constant offset from `v`, or from a value with the same
bits as `v` (see below), does not count: it reads or writes a field of the
object (`RRATIONAL(x)->num`, `RREGEXP(re)->src`, the flags, ...), and code
generation folds the offset into the instruction, which then addresses from
the register holding `v`, so the conservative GC finds `v` there. An offset
not constant (an element at a variable index) may be computed apart from `v`,
by strength reduction in a loop, and a call receiving `&RRATIONAL(x)->num`
gets only a pointer into the object, so these still count.

A call C is not checked where `v` is known to be a constant (Qnil, Qfalse,
...), as dominated by the edge on which `v` compares equal to it: a constant
is not an object in the heap.

`v` is considered live at C when

- `v`, or a value with the same bits (casts, phis and selects merging `v`, a
  value compared equal to `v` in the dominated region, a phi of the same block
  as one of these phis taking what it takes wherever that is not a constant, as
  clang splits `spat` in `rb_str_split_m` into two phis differing only where
  one is `Qnil`), is used after C. In a
  loop, a use in the next iteration after `v` is defined again is of a new
  value, so it does not count. Likewise a value `v` is made from
  (`x` in `v = rb_io_taint_check(x)`) computed again between `v` and C is a
  new value, and does not count,
- on every path from the definition of `v` to C, `v` is in a stack slot that
  stays in memory, as its address has escaped (as `RB_GC_GUARD(v)` does) or it
  is accessed with volatile loads or stores (as by `StringValue(v)` with
  `rb_string_value` inlined): it is stored or copied there, and the slot is neither overwritten nor ends its lifetime before C.
  Once the address escapes, the compiler cannot remove or delay stores to the
  slot, so `RB_GC_GUARD` anywhere in the function protects `v` as long as `v`
  is not reassigned and the slot lives. `v` may be in different slots on
  different paths (`link` and `link_orig` in `realpath_rec` of CRuby). A
  slot assigned `v` on some paths only (`link_orig` is `Qnil` on the others)
  does not count, nor does one holding a value merging `v` with a constant
  (`c ? v : Qnil`). For `v` merging values (a phi), the slot counts when
  each of them is stored there on its path, as when a variable is assigned
  `str = rb_obj_as_string(str)` and guarded. `v` loaded from a field or an
  element of such a slot (a struct or an array on the stack, as
  `opt->ext.enc.name` in `ruby_process_options`) is there when loaded, and
  stays there until any part of the slot is written, a call it is given to
  returns, or its lifetime ends.
- `v` is kept alive by the callers during the whole call of the function:
  - the receiver and the arguments of a method defined with
    `rb_define_method` and friends, which are on the VM stack during the call
    (with `argc == -1`, the values in `argv` too, unless the method writes to
    `argv` or is also called directly; with `argc == -2`, only the receiver,
    as the arguments are in an `Array` made for the call), or
  - an argument of a `static` function, when every caller keeps the passed
    value alive across the call in the same way.
  - the value returned by a function defined in the same file that always
    returns one of its arguments (when that is kept alive), or a value read
    through an argument that it only reads (when that points into `argv` of
    such a method), as `string_options` in the prism extension returns
    `argv[0]`. Functions with external
    linkage, or whose address is used otherwise (as a callback, in a table,
    ...), may have unknown callers, so their arguments are not considered
    kept.

Finally, a report is kept only when all of this holds on one path: following
the paths from the definition of `v`, tracking at once the slots holding `v`
and the values that are `v` or derived from it, C is reached with `v` in no
slot, and an access through a pointer derived from `v` follows. Otherwise
the slots and the pointer could be considered on different paths: in
`pack_pack` of CRuby, `v` is out of its slot at C only in a later iteration
where the call receives `""` rather than a pointer into `v`.

A call is considered not to trigger GC when it

- only reads memory (from LLVM's memory attributes),
- is a library function known to LLVM (`fstat`, `memcpy`, `malloc`, ...)
  other than `qsort`, which calls the function it is given (`atexit` only
  registers it), or
- is in a short list of functions whose implementations were checked not to GC
  when they return: CRuby functions (`rb_gc_writebarrier`,
  `rb_io_check_closed`, `rb_bug`, `ruby_xfree`, ...), system calls that LLVM does not know
  (`send`, `recv`, `setjmp`, ...) and zlib's checksums (`crc32`, `adler32`). See
  `isKnownNonGCFunction` in `src/GCGuardCheck.cpp`,
- calls a function of an encoding through `rb_encoding`
  (`enc->precise_mbc_enc_len`, ...; found by the TBAA type of the load of the
  function pointer), which are C functions in `enc/` that do not call back
  into Ruby, except `apply_all_case_fold`, which calls the callback it
  receives,
- is a function of GMP's integer, rational or low-level layers
  (`__gmpz_*`, `__gmpq_*`, `__gmpn_*`), which allocate with `malloc` as CRuby
  does not set GMP's memory functions,
- is a function of OpenSSL known not to call back into Ruby (see
  `isOpenSSLFunctionWithoutCallback`): ruby/openssl does not set OpenSSL's
  memory functions and registers `ex_data` without callbacks, so Ruby code
  runs only through the callbacks it sets (verification, the handshake, the
  session cache, the generation of keys, the password of PEM, ...). Taken as
  not calling them are the accessors (`*_get_*`, `*_get0_*`, `*_get1_*`),
  `*_up_ref`, `*_dup`, `*_cmp`, the functions of `BN` except those taking a
  `BN_GENCB`, of `ASN1_STRING` and of `EC_POINT`, and the setters
  `EVP_PKEY_CTX_set1_*`, `EVP_PKEY_CTX_add1_*` and `SSL_CTX_set_*` (setting a
  callback does not call it), or
- calls a function defined in the module (not a weak definition) whose body
  does not trigger GC by these rules, through the functions it calls in turn
  (see `GCEffects`). GC only on the paths of the callee that raise and never
  return does not count, as the caller does not go on there, except in a
  function that calls `setjmp` (`EC_PUSH_TAG` uses `__builtin_setjmp`), where
  a raise may come back. The GC itself frees objects without calling anything
  known to trigger GC, so the functions in `gc.c` and in the `gc` directory
  next to it, and the entry points of the GC implementation
  (`rb_gc_impl_new_obj`, ...), are taken to trigger GC whatever their bodies.
  Telling the files apart needs debug info (`-g`), and `gc.c` compiled into
  the module, from whose directory the `gc` directory is found (a directory
  named `gc` further up the paths does not count). A path relative in debug
  info (built with `-fdebug-compilation-dir=.`) is taken from the working
  directory of `opt`, as the directory it was built in is not recorded;
  files built in different directories this way and linked together may be
  mistaken for the GC's, which only adds reports. A GC built separately
  (modular GC) is called through function pointers, which count anyway.

A `VALUE` that is only accessed as a non-Ruby struct or as scalars (by its
TBAA type) is skipped, since callbacks for `rb_rescue`, `rb_protect` and
friends often receive a C pointer disguised as a `VALUE` (a struct, or an
array of arguments), while a Ruby object is accessed through its struct
(`RBasic`, `RString`, ...).

## Requirements

- LLVM 21 with development files (`llvm-21-dev` on Debian/Ubuntu) and clang 21
- CMake 3.20 or later
- Ruby with test-unit, to run the tests
- A configured CRuby source tree, for the headers used by the tests

## Build and test

```sh
cmake -S . -B build
cmake --build build
ruby test/test_gc_guard_check.rb
```

The tests compile the C files in `test/fixtures` with the CRuby headers and
check the reports. Functions named `bad_*` must be reported and `ok_*` must
not. They use these environment variables:

| Variable | Default |
|---|---|
| `RUBY_SRC` | `~/dev/ruby/ruby` |
| `RUBY_BUILD` | `$RUBY_SRC/build` (a configured build directory) |
| `LLVM_BIN` | `/usr/lib/llvm-21/bin` |
| `GC_GUARD_CHECK_PLUGIN` | `build/GCGuardCheck.so` |
| `GC_GUARD_CHECK_PRELOAD` | none (a library preloaded into `opt` only) |

To check the plugin itself for memory errors, build it with AddressSanitizer
and preload its runtime into `opt`:

```sh
cmake -S . -B build-asan -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_CXX_FLAGS="-fsanitize=address -fno-omit-frame-pointer" \
  -DCMAKE_SHARED_LINKER_FLAGS="-fsanitize=address -shared-libasan"
cmake --build build-asan
GC_GUARD_CHECK_PLUGIN=build-asan/GCGuardCheck.so \
GC_GUARD_CHECK_PRELOAD=$(clang -print-file-name=libclang_rt.asan-x86_64.so) \
  ruby test/test_gc_guard_check.rb
```

## Running on CRuby

Build CRuby with clang, so that the generated headers and the Makefiles of the
extensions exist:

```sh
mkdir ruby-clang && cd ruby-clang
path/to/ruby/configure CC=clang --disable-install-doc
make -j
```

Then run the checker over the core sources and the extensions:

```sh
tool/run-cruby.sh path/to/ruby-clang out
```

The reports are written to `out/reports.txt`:

```
gc-guard-check: rb_home_dir_of: pointer derived from %3 is used at .../include/ruby/internal/memory.h:714 after call to rb_str_resize at .../file.c:4940 without keeping it alive [origin=call]
```

Locations come from debug info, so a use inlined from a header (here `memcpy`
via `MEMCPY`) points into the header. `%3` is the `VALUE` in the IR, which is
kept in `out/<file>.ll`. A report not confirmed on one path (see Triaging
reports) has `[unconfirmed]` before `[origin=...]`, which always ends the
line; the summary counts them.

`origin` tells where `v` comes from and is useful for triage:

| origin | Meaning | Priority |
|---|---|---|
| `call` | Returned by a call in the function, e.g. a new object | High: likely referenced only from this frame |
| `loaded` | Loaded from memory | Lower: often reachable from where it was loaded |
| `argument` | A function argument | Lower: often kept by a caller in another file |

Set `WITH_EXT=0` to skip the extensions. A few files that need special compiler
flags (the SIMD implementations of BLAKE3) cannot be compiled by the script;
they do not use the Ruby API. If the checker itself fails on a file, the
reports are incomplete, so the script lists the file and exits with an error.

To check a file of your own, compile it to IR as the script does and run the
pass with `opt`. The reports are written to the standard output, where `opt`
also writes the bitcode unless given `-disable-output`, so always give it:

```sh
clang -O2 -g -S -emit-llvm -I... foo.c -o foo.ll
opt -load-pass-plugin=build/GCGuardCheck.so -passes=gc-guard-check \
  -disable-output foo.ll
```

### Reporting only new objects

With `-gc-guard-check-fresh-only` (passed to `opt`), only the reports where
`v` may be a new object referred to from nowhere else are kept: the kind found
to be real bugs in CRuby, as an object made by a conversion (`#to_str`,
`#to_io`) or returned by a method (`#inspect`). A value returned by a call is
taken as such, except from functions returning an object referred to from
elsewhere (`rb_ivar_get`, `rb_hash_aref`, `rb_ary_entry`, `rb_sym2str`, ...)
and from functions in the module whose returned values, followed in their
bodies, are all not such values (`rb_obj_fields`, returning the object itself
or its fields object). The arguments of a function followed are what the call
passes. The bodies of the GC (`gc.c` and the files under `gc/`, and the entry
points of a GC built separately) and of the VM running Ruby code
(`rb_vm_exec`, `vm_exec_core`) are not followed: what they return is read
from their memory (a free list, the stack of the VM), but may be a new object.
A call back to a function being followed is followed by its arguments only,
and reaching the depth limit inside a body followed, the value is taken as
possibly new. An argument is taken as such when a caller in the module passes
such a value and does not keep it across the call. That caller is named in
the report:

```
... without keeping it alive [passed by rb_str_downcase at .../string.c:10280] [origin=argument]
```

A value loaded from memory is taken as referred to from there, except from a
local variable. At its start, it is what is stored there: a call writing to
the variable (`StringValue(s)`, which may convert by `#to_str`), a store of a
part of it or a store not known may put a new object there, except
`rb_scan_args` with a format of numbers only, which writes elements of `argv`
or nil (any of them, so a new object in a local array given as `argv` is
followed), and the lookups of tables (`st_lookup`, `rb_id_table_lookup`,
`rb_hash_stlike_lookup`), which write a value found in the table. (A table
whose values are not marked, as a weak one, is not told apart.) Elsewhere in
it (an element of an array, a field of a struct), whose
stores are not tracked, it may be a new object, which is not reported while
the variable keeps it (`opt->src.enc.name` in `ruby_process_options`, see How
it works). An address chosen by a phi or a select is followed
by each of its choices, at the offset from each; a choice that is a local
variable read at an offset not known (an index not constant, or an address
moved around a loop) may hold a new object (the buffer of `ALLOCV_N`, on the
stack or in the heap by its size, read at an index). A function in the
module returning what an argument points to returns, through `argv`, an
object referred to from there, and
through the address of a local variable, what the variable holds at that
offset.

A new object written, on every path from where it is made to the call, to
where the GC finds it is not reported: a global variable (an atomic store
too), memory the caller gives through a pointer argument, an object not new
by `RB_OBJ_WRITE` (a store, not to the stack on any path, followed by a
`rb_gc_writebarrier` naming the object that only paths through the store
reach), or
by `rb_ivar_set`, `rb_iv_set`, `rb_hash_aset`, `rb_ary_push`, `rb_ary_store`
and `rb_const_set`, or one registered by `rb_gc_register_mark_object` and
`rb_vm_register_global_object`. Not looked for are a later write over it, a
global variable not marked (one not registered), memory the caller gives that
the GC does not look into (from `malloc`), and a write in a function not in
the module, other than those named. A function in the module given the
object writes it if it does so on every path to its return, as
`pinned_list_store` writes the object `ibf_load_object` loads into the list
of the load by `RB_OBJ_WRITE`; in it, memory an argument points to does not
count, the owners are judged as what the call passes, and a call back to a
function being looked at (recursion) is not taken to write. A write to a
struct on the stack does not count, its stores not being tracked.
A new object written so before a function in the module returns it, or
before it is merged in a phi with other values, on the path it comes from,
is not taken as new from there (as `power_cache_get_power` puts a new
`Bignum` in its cache and registers it, or returns one put there first). In
a function followed from its caller, memory an argument points to does not
count, as it may be the caller's stack.

Callers in
other files are seen when the files are linked into one module: after
`tool/run-cruby.sh`,

```sh
tool/run-cruby-linked.sh out
```

links the IR of the CRuby core (not the extensions) and writes the reports
in this mode to `out/core-fresh.txt`.

To measure the modes, the guards added by 33 past fixes of missing
`RB_GC_GUARD` were removed from CRuby (ab4a5d7059), and the checker run on
the core and the extensions. In this mode (linked), it reports 71 values, 49
of them at the sites of those fixes, and finds 32 of the 33: the one missed,
`source` in `pm_parse_string`, is kept by every caller now. By default, it
reports 435 values linked, or 479 file by file, and finds all of them.
`evaluation/run.sh` measures them again (see
[evaluation/README.md](evaluation/README.md)).

## Triaging reports

Most reports are not bugs, so it pays to start from the shapes that turned
out to be bugs in CRuby:

- A pointer into a new string, or a string converted with `#to_str`, is
  passed to a call that allocates before copying from it: `rb_str_buf_cat`
  resizing the destination, `rb_str_new`, `rb_str_tmp_new`, ...
  (`pack("w")`, `String#scrub` with a replacement responding to `#to_str`,
  `IO#set_encoding`, `rb_home_dir_of`, `append_fspath`).
- A pointer into the hidden array of `NEW_MEMO_FOR` is used after the block
  or `#<=>` is called, once `rb_block_call` has returned
  (`Enumerable#minmax`).

Grepping `reports.txt` for these calls (`after call to rb_str_cat`, `after
call to rb_yield`, ...) finds them quickly. The common false reports are:

- `v` is reachable from an object or a struct: the string of a
  `StringScanner`, the buffer of a zlib stream, the source of a `Regexp`, the
  arguments kept in an `Enumerator`, ...
- The call does not trigger GC in practice, but is not known to the checker
  (`rb_st_lookup` on a table with ID keys, a callback of `rb_id_table_foreach`
  that does not allocate, debug dumps with `ruby_snprintf`, ...).
- `v` is out of its slots on a path where the pointer used after the call is
  not from `v`, when the confirmation on one path gives up (see Limitations).
  Such a report is marked `[unconfirmed]`.

To check a report, build CRuby with AddressSanitizer
(`cflags="-fsanitize=address -fno-omit-frame-pointer" LDFLAGS=-fsanitize=address`)
and run the code under `GC.stress = true`. When it does not crash, the value
is often kept alive only by stale copies below the stack pointer, left by
earlier calls. With gdb, break at the call that may trigger GC and check that
no register and no slot between the stack pointer and the stack top holds
`v`, then break at `gc_mark_maybe_internal` with `$rsi == v` while the call
runs, to see where it is marked from. Calling functions from gdb overwrites
the stack below the stack pointer, which may make the bug show up.

## Limitations

Reports are candidates to be checked by reading the code, not confirmed bugs.
By default, when the analysis cannot tell, it errs on the side of reporting:
a false report costs some reading, while a missed one leaves a bug. With
`-gc-guard-check-fresh-only`, it reports only the values that may be new
objects, missing those referred to from elsewhere that are not kept there
(see "Reporting only new objects"). The known cases of each kind are listed
below.

The target is an object that GC may free while a pointer into it is used.
An object kept alive but moved by compaction leaves a pointer into its body
dangling too (the bytes of an embedded string, a `TypedData` embedded in the
object). Such a pointer is reported by default only when `v` itself is not
kept, and is not looked for in particular: with
`-gc-guard-check-fresh-only`, an object held by another one is not
reported.

It analyzes the IR from `clang -O2`, while CRuby is usually built with `-O3`,
often with GCC. Register allocation and stack slot reuse are not modeled; a
value that is dead in the IR may still happen to be in a register or a stale
stack slot, which also makes these bugs hard to reproduce.

Missed reports:

- A call that receives `v` is assumed to keep it during the call, as
  `rb_str_resize(str, ...)` does. If the callee is done with `v` before it
  triggers GC, the report is missed.
- The knowledge of CRuby functions (the functions that do not trigger GC, or
  that only read `argv`) comes from reading their implementations, and
  assumes the default GC.
- A function with a body is decided from what the IR shows. Without debug
  info, a function of the GC that is not an entry point of the GC
  implementation is decided from its body, which does not show that it frees
  objects. Inline assembly is taken not to trigger GC.
- With `-gc-guard-check-fresh-only`, a store of `v` followed by a
  `rb_gc_writebarrier` naming it is taken as `RB_OBJ_WRITE` even when some
  paths from the store skip the barrier for another reason than `v` being a
  special constant (as `RB_OBJ_WRITE` does), since the branches between them
  are not looked at.

False reports:

- Apart from the callers of methods and `static` functions above, it cannot
  tell that `v` is reachable from elsewhere: a global table, an object field,
  or the frame of a caller in another file. Most reports with
  `origin=argument` and `origin=loaded` are of this kind.
- Library functions that LLVM does not know, such as OpenSSL's, are treated as
  possibly triggering GC unless listed. Being in a system library is not
  enough: OpenSSL calls back into Ruby through callbacks registered earlier
  (`SSL_CTX_set_verify`, ...), and zlib allocates through `xmalloc`.
- Indirect calls, other than those through the functions of an encoding, are
  treated as possibly triggering GC. In CRuby they are
  mostly callbacks (`rb_class_foreach_subclass`, the interface of random
  number generators, ...), which may run any code.
- A function defined in the module is taken to trigger GC when any call in
  it may, on any path that returns, even if that path is not taken for the
  arguments of the call in question. Running the checker on each file sees
  the bodies in that file only; link the files (see "Running on CRuby") to
  see the rest.
- A use of `v` by a phi at the edge from an `invoke` (or `callbr`) that may
  trigger GC is not counted, as the use is taken to be at the end of the
  block, which is the call itself. This does not happen in C.
- Beyond 32 stack slots or 32 copies between them for a value, the rest are
  not tracked, and `v` there does not count.
- A call receiving the address of a slot holding `v` is taken to store
  another value there when it returns, as `rb_string_value(&v)` does after
  converting, unless it only reads the argument (`readonly`, or `argv` of a
  function of CRuby taking `const VALUE *argv`, or `rb_gc_guarded_ptr_val` of
  `RB_GC_GUARD` without asm), which counts only for the address of the slot
  itself, not of a variable holding it. The address is
  followed through GEPs, phis, selects, casts, freezes, calls returning it
  (`rb_gc_guarded_ptr_val`, through which `RB_GC_GUARD(v) = other` stores),
  integers (`(VALUE)&v` as the data of a callback, also through up to 8
  operations on it, with the offset unknown after them) and allocas holding it (pointer
  variables, fields of a struct passed to a callback, read back from the
  offsets it is stored at), up to 4 levels of holders. An asm stores there
  only through a memory output or with a memory clobber, not a memory input
  as by `RB_GC_GUARD`. A holder copied by `memcpy` holds the same addresses.
  When the address is held deeper, stored to memory other than an alloca, or
  used in a way not followed (a cmpxchg, an aggregate, ...), the slot is not
  taken to hold `v`, so that an unexpected use leads to a report rather than
  to a missed one. A function storing there before triggering GC is not
  seen.
- The confirmation on one path gives up, keeping the report, beyond 64 values
  that are `v` or derived from it, 32 slots, 8 values `v` is made from as is
  (`v = rb_io_taint_check(x)`, counting `v`), 200000 blocks scanned for a call,
  or 1000000 for all the calls of a `v` (so the calls checked first may use
  it up for the others).

Cost:

- Following arguments around cycles of calls, and the paths through stack
  slots, may take long for some shapes of code. On CRuby the whole run takes
  about a minute.

## License

MIT. See [LICENSE](LICENSE).
