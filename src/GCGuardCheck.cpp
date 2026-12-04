// gc-guard-check: an LLVM pass that detects missing RB_GC_GUARD
//
// Reports a pointer p derived from a VALUE v (RSTRING_PTR(v), ...) that is
// used after a call C that may trigger GC, while v is not live at C (so
// nothing guarantees that v is still on the stack or in a register there).

#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/MapVector.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/Analysis/TargetLibraryInfo.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/DebugInfoMetadata.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Operator.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/SaveAndRestore.h"
#include "llvm/Support/raw_ostream.h"

#include <cassert>
#include <functional>

using namespace llvm;

// Keeps only the reports where v may be a new object referred to from nowhere
// else (see CallerAnalysis::freshSource), the kind found to be real bugs
static cl::opt<bool>
    FreshOnly("gc-guard-check-fresh-only",
              cl::desc("Report only values that may be new objects referred "
                       "to from nowhere else"));

namespace {

// Reachability between instructions. LLVM's isPotentiallyReachable gives up
// after exploring a limited number of blocks and answers "reachable", which
// causes both false positives and false negatives in large functions. Here
// reachability is unbounded: the set of blocks reachable from each queried
// block is computed on demand and cached.
class Reachability {
public:
  explicit Reachability(Function &F) {
    unsigned N = 0;
    for (BasicBlock &BB : F)
      Index[&BB] = N++;
  }

  // Whether To may be executed after From (true when From == To, rather than
  // asking whether the instruction can be reached again).
  bool reaches(const Instruction *From, const Instruction *To) const {
    if (From == To)
      return true;
    const BasicBlock *FB = From->getParent(), *TB = To->getParent();
    if (FB == TB && From->comesBefore(To))
      return true;
    return successorsReach(FB).test(Index.lookup(TB));
  }

  // Whether To may be executed after From has completed. Unlike reaches, To
  // == From only when the instruction can be executed again (in a loop).
  bool reachesAfter(const Instruction *From, const Instruction *To) const {
    if (From != To)
      return reaches(From, To);
    const BasicBlock *B = From->getParent();
    return successorsReach(B).test(Index.lookup(B));
  }

  // Like reachesAfter, but without executing the definition of X in between.
  // When the definition is executed again in a loop, X is a new value, so
  // what is reached that way is not about the value X had at From.
  bool reachesAfterWithSameValue(const Value *X, const Instruction *From,
                                 const Instruction *To) const {
    if (!reachesAfter(From, To))
      return false;
    auto *Def = dyn_cast<Instruction>(X);
    // A definition outside cycles is executed at most once, so not again if it
    // cannot be executed after From (it may be for the first time)
    if (!Def || (!inCycle(Def->getParent()) && !reachesAfter(From, Def)))
      return true;
    const BasicBlock *FB = From->getParent(), *DB = Def->getParent(),
                     *TB = To->getParent();
    for (auto It = std::next(From->getIterator()); It != FB->end(); ++It) {
      if (&*It == To)
        return true;
      if (&*It == Def)
        return false;
    }
    if (!successorsReachAvoiding(FB, DB).test(Index.lookup(TB)))
      return false;
    // Entering the block of Def, only the instructions before Def are reached
    return TB != DB || To->comesBefore(Def);
  }

  // Whether To may be executed after From without executing any of Avoid in
  // between
  bool reachesAvoiding(const Instruction *From, const Instruction *To,
                       const SmallPtrSetImpl<const Instruction *> &Avoid) const {
    // Scans the instructions from It in its block: true when To comes first,
    // false when one of Avoid does, and nullopt at the end of the block
    auto Scan = [&](BasicBlock::const_iterator It,
                    BasicBlock::const_iterator End) -> std::optional<bool> {
      for (; It != End; ++It) {
        if (&*It == To)
          return true;
        if (Avoid.contains(&*It))
          return false;
      }
      return std::nullopt;
    };
    const BasicBlock *FB = From->getParent();
    if (auto R = Scan(std::next(From->getIterator()), FB->end()))
      return *R;
    SmallPtrSet<const BasicBlock *, 32> Seen;
    SmallVector<const BasicBlock *, 32> Worklist(succ_begin(FB), succ_end(FB));
    while (!Worklist.empty()) {
      const BasicBlock *B = Worklist.pop_back_val();
      if (!Seen.insert(B).second)
        continue;
      auto R = Scan(B->begin(), B->end());
      if (R && *R)
        return true;
      if (!R)
        Worklist.append(succ_begin(B), succ_end(B));
    }
    return false;
  }

private:
  bool inCycle(const BasicBlock *BB) const {
    return successorsReach(BB).test(Index.lookup(BB));
  }

  // The blocks entered from the successors of BB without going through
  // Avoid (which is entered, but not left)
  const BitVector &successorsReachAvoiding(const BasicBlock *BB,
                                           const BasicBlock *Avoid) const {
    auto Key = std::make_pair(BB, Avoid);
    auto It = AvoidingCache.find(Key);
    if (It != AvoidingCache.end())
      return It->second;
    BitVector Seen(Index.size());
    SmallVector<const BasicBlock *, 32> Worklist(succ_begin(BB), succ_end(BB));
    while (!Worklist.empty()) {
      const BasicBlock *B = Worklist.pop_back_val();
      unsigned I = Index.lookup(B);
      if (Seen.test(I))
        continue;
      Seen.set(I);
      if (B != Avoid)
        Worklist.append(succ_begin(B), succ_end(B));
    }
    return AvoidingCache[Key] = std::move(Seen);
  }

  // The blocks reachable from BB through one or more edges
  const BitVector &successorsReach(const BasicBlock *BB) const {
    auto It = Cache.find(BB);
    if (It != Cache.end())
      return It->second;
    BitVector Seen(Index.size());
    SmallVector<const BasicBlock *, 32> Worklist(succ_begin(BB), succ_end(BB));
    while (!Worklist.empty()) {
      const BasicBlock *B = Worklist.pop_back_val();
      unsigned I = Index.lookup(B);
      if (Seen.test(I))
        continue;
      Seen.set(I);
      Worklist.append(succ_begin(B), succ_end(B));
    }
    return Cache[BB] = std::move(Seen);
  }

  DenseMap<const BasicBlock *, unsigned> Index;
  mutable DenseMap<const BasicBlock *, BitVector> Cache;
  mutable DenseMap<std::pair<const BasicBlock *, const BasicBlock *>, BitVector>
      AvoidingCache;
};

bool returnsMemoryOwnedByArgument(const CallBase &CB);

// Collects the pointers derived from v. Uses an insertion-ordered set so that
// reports are deterministic.
SmallSetVector<Value *, 16> collectDerivedPointers(IntToPtrInst *Base) {
  SmallSetVector<Value *, 16> Derived;
  SmallVector<Value *, 16> Worklist{Base};
  while (!Worklist.empty()) {
    Value *P = Worklist.pop_back_val();
    if (!Derived.insert(P))
      continue;
    for (User *U : P->users()) {
      if (isa<GetElementPtrInst, PHINode, SelectInst, BitCastInst,
              AddrSpaceCastInst>(U)) {
        Worklist.push_back(U);
      } else if (auto *LI = dyn_cast<LoadInst>(U)) {
        // A pointer to a buffer owned by the object (heap.ptr, ...)
        if (LI->getType()->isPointerTy())
          Worklist.push_back(LI);
      } else if (auto *CB = dyn_cast<CallBase>(U);
                 CB && returnsMemoryOwnedByArgument(*CB)) {
        Worklist.push_back(CB);
      }
    }
  }
  return Derived;
}

// Accesses through the derived pointers. A call receiving a derived pointer as
// an argument also counts, as the callee may read or write through it. If the
// call may trigger GC, the callee may access the pointer after GC (rb_str_new
// allocates the object before copying).
SmallVector<Instruction *, 8>
collectDerivedAccesses(const SmallSetVector<Value *, 16> &Derived) {
  SmallVector<Instruction *, 8> Accesses;
  for (Value *P : Derived)
    for (User *U : P->users()) {
      if (auto *LI = dyn_cast<LoadInst>(U); LI && LI->getPointerOperand() == P)
        Accesses.push_back(LI);
      else if (auto *SI = dyn_cast<StoreInst>(U);
               SI && SI->getPointerOperand() == P)
        Accesses.push_back(SI);
      else if (auto *CB = dyn_cast<CallBase>(U);
               CB && CB->hasArgument(P) && !CB->isLifetimeStartOrEnd())
        Accesses.push_back(CB);
    }
  return Accesses;
}

// Whether I loads or stores at a constant offset from an alias of v (a field
// of the object, or its flags). The address folds into the instruction, which
// then addresses from the register holding the alias, so v is alive there, as
// when the alias itself is used (see collectValueAliases): code generation
// sinks such addresses into the blocks using them. An address at an index not
// constant may be computed apart from v (strength reduction in a loop), and a
// call gets only the pointer into the object.
bool accessesAtConstantOffsetFrom(const Instruction *I,
                                  const SmallPtrSet<Value *, 8> &Aliases) {
  const Value *P;
  if (auto *LI = dyn_cast<LoadInst>(I))
    P = LI->getPointerOperand();
  else if (auto *SI = dyn_cast<StoreInst>(I))
    P = SI->getPointerOperand();
  else
    return false;
  while (auto *GEP = dyn_cast<GEPOperator>(P)) {
    if (!GEP->hasAllConstantIndices())
      return false;
    P = GEP->getPointerOperand();
  }
  return Aliases.contains(P);
}

// Whether the TBAA access tag (base type, access type, offset) of I is of an
// access as a scalar, not as a field of a struct. A struct type node is {name,
// (type, offset)...}, and a scalar type node {name, parent, 0} has the same
// shape as a struct of a single field, but the tag of an access as a scalar
// has it as both the base type and the access type, while that of a field has
// the struct as the base type.
bool isTBAAScalarAccess(const Instruction &I) {
  MDNode *Tag = I.getMetadata(LLVMContext::MD_tbaa);
  return Tag && Tag->getNumOperands() >= 3 &&
         Tag->getOperand(0) == Tag->getOperand(1);
}

// Returns the name of the base type of the TBAA access tag of I if it is a
// struct
std::optional<StringRef> tbaaBaseTypeName(const Instruction &I) {
  MDNode *Tag = I.getMetadata(LLVMContext::MD_tbaa);
  if (!Tag || Tag->getNumOperands() < 3 || isTBAAScalarAccess(I))
    return std::nullopt;
  auto *Base = dyn_cast<MDNode>(Tag->getOperand(0));
  if (!Base || Base->getNumOperands() < 3)
    return std::nullopt;
  if (auto *Name = dyn_cast<MDString>(Base->getOperand(0)))
    return Name->getString();
  return std::nullopt;
}

bool isRubyObjectStruct(StringRef Name) {
  static const StringSet<> Names = {
      "RBasic",   "RArray",  "RBignum", "RClass",    "RComplex", "RData",
      "RFile",    "RFloat",  "RHash",   "RMatch",    "RObject",  "RRational",
      "RRegexp",  "RString", "RStruct", "RSymbol",   "RTypedData"};
  return Names.contains(Name);
}

// Whether v is used as a Ruby object. A C pointer is sometimes passed as a
// VALUE (a C struct, or an array of arguments to a callback of rb_protect), so
// TBAA tags tell them apart: a Ruby object is accessed through its struct
// (RBasic, RString, ...). v is considered not a Ruby object only when it is
// accessed only as non-Ruby structs or as scalars; without a clue it is
// conservatively treated as a Ruby object.
bool isUsedAsRubyObject(const SmallVector<Instruction *, 8> &Accesses) {
  bool SeenOtherAccess = false;
  for (Instruction *I : Accesses) {
    if (auto Name = tbaaBaseTypeName(*I)) {
      if (isRubyObjectStruct(*Name))
        return true;
      SeenOtherAccess = true;
    } else if (isTBAAScalarAccess(*I)) {
      SeenOtherAccess = true;
    }
  }
  return !SeenOtherAccess;
}

// Functions whose implementations were checked not to have triggered GC when
// they return normally (matched exactly). Before adding one, check that the
// paths that return do not free or move objects, allocate through ruby_xmalloc
// and friends, or call Ruby-level code. GC on paths that raise and never return
// is fine.
bool isKnownNonGCFunction(StringRef Name) {
  static const StringSet<> Names = {
      // Only marks and records in the remembered set, allocating with plain
      // malloc (with the default GC)
      "rb_gc_writebarrier",
      // Only greys the object or records it in the remembered set
      "rb_gc_writebarrier_remember",
      // Only returns &errno
      "rb_errno_ptr",
      // Only returns the current execution context
      "rb_current_ec",
      // Only save the registers (see callsReturnsTwice for what a raise
      // coming back to them means)
      "setjmp",
      "_setjmp",
      "__sigsetjmp",
      "sigsetjmp",
      // Only look up an ID table or return the size of an st_table
      // (rb_st_lookup is not here: it may call #hash and #eql? of the keys)
      "rb_id_table_lookup",
      "rb_st_table_size",
      // Only call the C functions of the encoding, or compare bytes
      "rb_enc_precise_mbclen",
      "rb_enc_ascget",
      "rb_memsearch",
      "rb_memcicmp",
      // Only looks up the name table of the regexp
      "onig_name_to_group_numbers",
      // libc system call wrappers that LLVM does not know as library
      // functions (the __*_chk ones are used with _FORTIFY_SOURCE). They
      // never call back into Ruby; a signal handler of Ruby only records
      // the signal.
      "fcntl",
      "send",
      "sendto",
      "recv",
      "__recv_chk",
      "recvfrom",
      "__recvfrom_chk",
      "sleep",
      "pthread_setname_np",
      // zlib's checksums, which only compute over the buffer. Unlike them,
      // deflate and friends allocate through the zalloc of the stream, which
      // the zlib extension sets to a function using xmalloc.
      "crc32",
      "crc32_z",
      "adler32",
      "adler32_z",
      // Free memory, which with the default GC only counts the freed size
      // down (objspace_malloc_increase runs GC only for an allocation)
      "ruby_xfree",
      "ruby_xfree_sized",
      "ruby_mimfree",
      // Writes the message with C functions (vsnprintf) and ends the
      // process, so a pointer it receives is read before anything could
      // trigger GC. Unlike it, rb_raise formats the message while
      // allocating it.
      "rb_bug",
      // The following may GC only on paths that raise and never return, so
      // they have not triggered GC when they return normally.
      // Only raises if fptr is NULL
      "rb_io_check_initialized",
      // In addition, processes interrupts and raises if fd < 0
      "rb_io_check_closed",
      // rb_check_frozen raises if frozen. The branch for chilled strings is
      // not taken for IO objects
      "rb_io_taint_check",
  };
  return Names.contains(Name);
}

// Whether CB calls a function of an encoding (rb_encoding, which is
// OnigEncodingTypeST), found by the TBAA tag of the load of the function
// pointer. They are C functions in enc/ that do not call back into Ruby,
// except apply_all_case_fold, which calls the callback it receives.
bool isEncodingFunctionCall(const CallBase &CB) {
  auto *L = dyn_cast<LoadInst>(CB.getCalledOperand()->stripPointerCasts());
  if (!L || tbaaBaseTypeName(*L) != "OnigEncodingTypeST")
    return false;
  // The tag is {base type, access type, offset}, and the base type node is
  // {name, (field type, field offset)...}
  MDNode *Tag = L->getMetadata(LLVMContext::MD_tbaa);
  auto *Base = cast<MDNode>(Tag->getOperand(0));
  // apply_all_case_fold is the 10th field
  constexpr unsigned ApplyAllCaseFoldIndex = 9;
  unsigned FieldOffsetOperand = 2 + 2 * ApplyAllCaseFoldIndex;
  if (Base->getNumOperands() <= FieldOffsetOperand)
    return false;
  auto *Offset = mdconst::dyn_extract<ConstantInt>(Tag->getOperand(2));
  auto *ApplyAllCaseFoldOffset =
      mdconst::dyn_extract<ConstantInt>(Base->getOperand(FieldOffsetOperand));
  return Offset && ApplyAllCaseFoldOffset &&
         Offset->getZExtValue() != ApplyAllCaseFoldOffset->getZExtValue();
}

// The functions of GMP's integer, rational and low-level layers (mpz_*, mpq_*
// and mpn_*, which gmp.h names __gmpz_* and so on). GMP allocates with the
// functions set by mp_set_memory_functions, which CRuby does not set, so they
// are malloc and friends, and it does not call back into Ruby.
bool isGMPFunction(StringRef Name) {
  return Name.starts_with("__gmpz_") || Name.starts_with("__gmpq_") ||
         Name.starts_with("__gmpn_");
}

// Whether the name is of a function of OpenSSL (libcrypto, libssl), by the
// prefixes of the parts of it used by ruby/openssl
bool isOpenSSLName(StringRef Name) {
  static const char *const Prefixes[] = {
      "BN_",    "ASN1_",   "EVP_",  "SSL_",  "X509", "EC_",  "TS_",  "OBJ_",
      "PKCS7_", "PKCS12_", "OCSP_", "OSSL_", "DH_",  "RSA_", "DSA_", "BIO_"};
  return any_of(Prefixes, [&](const char *P) { return Name.starts_with(P); });
}

// Whether CB returns a pointer into memory its argument owns, without a new
// reference: a *_get0_* function of OpenSSL (X509_STORE_CTX_get0_chain), by
// the convention of its names
bool returnsMemoryOwnedByArgument(const CallBase &CB) {
  const Function *Callee = CB.getCalledFunction();
  return Callee && isOpenSSLName(Callee->getName()) &&
         Callee->getName().contains("_get0_");
}

// The functions of OpenSSL known not to call back into Ruby. ruby/openssl
// does not set the memory functions of OpenSSL (CRYPTO_set_mem_functions), so
// it allocates with malloc, and it registers ex_data indices without
// callbacks: Ruby code runs only through the callbacks it sets, of the
// verification (X509_verify_cert, the handshake), the session cache, ALPN,
// keylog, ... (SSL_connect, SSL_read, ...), the generation of keys
// (EVP_PKEY_keygen) and the password of PEM (PEM_read_bio_*), or a BN_GENCB
// given. Taken as not calling them are the accessors (*_get_*, *_get0_*,
// *_get1_*), the counting of references, copying and comparing (*_up_ref,
// *_dup, *_cmp), the functions of BN except those taking a BN_GENCB, of
// ASN1_STRING and of EC_POINT, and the setters of contexts storing what they
// are given (EVP_PKEY_CTX_set1_*, EVP_PKEY_CTX_add1_*, SSL_CTX_set_*, which
// set a callback without calling it).
bool isOpenSSLFunctionWithoutCallback(StringRef Name) {
  if (!isOpenSSLName(Name))
    return false;
  if (Name.starts_with("BN_generate_prime") ||
      Name.starts_with("BN_is_prime") || Name == "BN_check_prime")
    return false;
  return Name.contains("_get_") || Name.contains("_get0_") ||
         Name.contains("_get1_") || Name.ends_with("_up_ref") ||
         Name.ends_with("_dup") || Name.ends_with("_cmp") ||
         Name.starts_with("BN_") || Name.starts_with("ASN1_STRING_") ||
         Name.starts_with("EC_POINT_") ||
         Name.starts_with("EVP_PKEY_CTX_set1_") ||
         Name.starts_with("EVP_PKEY_CTX_add1_") ||
         Name.starts_with("SSL_CTX_set_");
}

// Functions checked to return their first argument as is
bool returnsFirstArgument(const CallBase &CB) {
  static const StringSet<> Names = {
      "rb_io_taint_check",
  };
  const Function *Callee = CB.getCalledFunction();
  return Callee && CB.arg_size() >= 1 && Names.contains(Callee->getName());
}

// Library functions known to LLVM, such as libc's, never call back into Ruby,
// so they do not trigger GC, except qsort, which calls the function it is
// given (a function or a variable). Of the others taking a function, atexit
// and __cxa_atexit only register it. (A stream of fopencookie, calling its
// functions from stdio, is not looked for.) This holds for the functions
// LLVM 21 knows (TargetLibraryInfo.def): when moving to another LLVM, check
// whether it knows more functions calling one given (bsearch, ...), which
// would otherwise be taken not to trigger GC.
bool isLibraryCallWithoutCallback(const Function &Callee,
                                  const TargetLibraryInfo &TLI) {
  LibFunc LF;
  return TLI.getLibFunc(Callee, LF) && TLI.has(LF) && LF != LibFunc_qsort;
}

// The entry points of the GC implementation (gc/gc_impl.h) that may run GC.
// The default GC is compiled into gc.c, where they are found as files of the
// GC (see isInGCFiles); the names are for IR without debug info.
bool isGCEntryFunction(StringRef Name) {
  static const StringSet<> Names = {
      "rb_gc_impl_start",       "rb_gc_impl_prepare_heap",
      "rb_gc_impl_gc_rest",     "rb_gc_impl_new_obj",
      "rb_gc_impl_malloc",      "rb_gc_impl_calloc",
      "rb_gc_impl_realloc",     "rb_gc_impl_adjust_memory_usage",
  };
  return Names.contains(Name);
}

// The absolute path of a file in debug info, without . and ... A path still
// relative with the directory of the compilation (built with
// -fdebug-compilation-dir=.) is taken from the working directory, as the
// directory it was built in is not recorded; files built in different
// directories this way may then be mistaken for the GC's, which only adds
// reports. Without the working directory, the path stays relative.
std::string fullPath(const DIFile &File) {
  SmallString<256> Path(File.getDirectory());
  sys::path::append(Path, File.getFilename());
  if (sys::path::is_absolute(File.getFilename()))
    Path = File.getFilename();
  if (SmallString<256> Absolute(Path); !sys::fs::make_absolute(Absolute))
    Path = Absolute;
  sys::path::remove_dots(Path, /*remove_dot_dot=*/true);
  return std::string(Path);
}

// The directories of the files compiled as gc.c in M: the roots of the
// sources of Ruby, where the GC is gc.c and the files under gc/
SmallVector<std::string, 1> gcSourceRoots(const Module &M) {
  SmallVector<std::string, 1> Roots;
  for (const DICompileUnit *CU : M.debug_compile_units()) {
    std::string Path = fullPath(*CU->getFile());
    if (sys::path::filename(Path) != "gc.c")
      continue;
    std::string Root(sys::path::parent_path(Path));
    if (!is_contained(Roots, Root))
      Roots.push_back(Root);
  }
  return Roots;
}

// Whether F is defined in a file of the GC: gc.c, or a file under gc/ next to
// it (the default GC in gc/default/default.c is included into gc.c), found
// from the root of the sources, so that a directory named gc further up does
// not count. The GC frees and moves objects without calling anything known to
// trigger GC, and its entry points may be inlined into their callers, so its
// bodies cannot tell whether they run GC. A GC built separately (modular GC)
// is called through function pointers, which are taken to trigger GC anyway.
bool isInGCFiles(const Function &F, ArrayRef<std::string> Roots) {
  const DISubprogram *SP = F.getSubprogram();
  if (!SP || !SP->getFile())
    return false;
  std::string Path = fullPath(*SP->getFile());
  return any_of(Roots, [&](const std::string &Root) {
    SmallString<256> GCFile(Root), GCDir(Root);
    sys::path::append(GCFile, "gc.c");
    sys::path::append(GCDir, "gc");
    GCDir += sys::path::get_separator();
    return Path == GCFile || StringRef(Path).starts_with(GCDir);
  });
}

// The files of the GC in a module (see isInGCFiles), with what was found for
// each function: finding the path of a function asks for the working
// directory, and the same callees are asked about from many calls.
class GCFiles {
public:
  explicit GCFiles(const Module &M) : Roots(gcSourceRoots(M)) {}

  bool contains(const Function &F) const {
    auto [It, Inserted] = InGCFiles.try_emplace(&F, false);
    if (Inserted)
      It->second = isInGCFiles(F, Roots);
    return It->second;
  }

private:
  SmallVector<std::string, 1> Roots;
  mutable DenseMap<const Function *, bool> InGCFiles;
};

// Whether F has a body that is the one run: not a declaration, and not a weak
// definition that another one may replace at link time
bool hasKnownBody(const Function &F) {
  return !F.isDeclaration() && !F.isInterposable();
}

// Whether F calls setjmp, or another function that returns twice. Ruby's tags
// (EC_PUSH_TAG) use __builtin_setjmp, which is llvm.eh.sjlj.setjmp without
// the returns_twice attribute. A raise in a callee may come back to F, which
// then goes on and returns normally.
bool callsReturnsTwice(const Function &F) {
  return any_of(instructions(F), [](const Instruction &I) {
    auto *CB = dyn_cast<CallBase>(&I);
    if (!CB)
      return false;
    if (auto *II = dyn_cast<IntrinsicInst>(CB))
      return II->getIntrinsicID() == Intrinsic::eh_sjlj_setjmp;
    return CB->hasFnAttr(Attribute::ReturnsTwice);
  });
}

// Whether a call may trigger GC. A call to a function defined in the module is
// decided from its body and the functions it calls, in turn; other calls by
// what is known of the callee. GC writes memory, so a call that only reads
// memory (as LLVM's memory attributes tell) does not trigger GC.
//
// What matters is GC before the call returns to the caller, so GC only on the
// paths of the callee that raise and never return does not count (calls to
// noreturn functions in a body are skipped), except in a function that calls
// setjmp, where a raise may come back.
class GCEffects {
public:
  GCEffects(Module &M, FunctionAnalysisManager &FAM, const GCFiles &Files)
      : FAM(FAM), GC(Files) {
    for (Function &F : M)
      if (hasKnownBody(F) && callsReturnsTwice(F))
        CatchesRaise.insert(&F);
    compute(M, /*AtAll=*/true, MayGCAtAll);
    compute(M, /*AtAll=*/false, MayGCOnReturn);
  }

  // Whether C may trigger GC before it returns, or before control comes back
  // to its function through setjmp
  bool mayTriggerGC(const CallBase &C) {
    return callMayTriggerGC(C, CatchesRaise.contains(C.getFunction()));
  }

private:
  // With AtAll, GC on the paths where the callee raises counts
  bool callMayTriggerGC(const CallBase &CB, bool AtAll) {
    if (CB.isInlineAsm() || isa<IntrinsicInst>(CB))
      return false;
    if (CB.onlyReadsMemory())
      return false;
    const Function *Callee = CB.getCalledFunction();
    if (!Callee)
      return !isEncodingFunctionCall(CB);
    if (isKnownNonGCFunction(Callee->getName()) ||
        isGMPFunction(Callee->getName()) ||
        (!hasKnownBody(*Callee) &&
         isOpenSSLFunctionWithoutCallback(Callee->getName())))
      return false;
    if (isGCEntryFunction(Callee->getName()) ||
        GC.contains(*Callee))
      return true;
    if (hasKnownBody(*Callee))
      return (AtAll ? MayGCAtAll : MayGCOnReturn).contains(Callee);
    auto &TLI = FAM.getResult<TargetLibraryAnalysis>(
        const_cast<Function &>(*CB.getFunction()));
    return !isLibraryCallWithoutCallback(*Callee, TLI);
  }

  // Whether CB makes its function trigger GC: before it returns normally, or
  // with AtAll, at all
  bool makesCallerTriggerGC(const CallBase &CB, bool AtAll) {
    bool Catches = CatchesRaise.contains(CB.getFunction());
    if (!AtAll && !Catches && CB.doesNotReturn())
      return false;
    return callMayTriggerGC(CB, AtAll || Catches);
  }

  // The functions with known bodies that may trigger GC, found from the calls
  // that do and then from their callers, so that recursion is handled
  void compute(Module &M, bool AtAll, DenseSet<const Function *> &Set) {
    SmallVector<const Function *, 64> Worklist;
    auto Add = [&](const Function *F) {
      if (Set.insert(F).second)
        Worklist.push_back(F);
    };
    for (Function &F : M) {
      if (!hasKnownBody(F))
        continue;
      if (any_of(instructions(F), [&](Instruction &I) {
            auto *CB = dyn_cast<CallBase>(&I);
            return CB && makesCallerTriggerGC(*CB, AtAll);
          }))
        Add(&F);
    }
    while (!Worklist.empty()) {
      const Function *F = Worklist.pop_back_val();
      for (const User *U : F->users()) {
        auto *CB = dyn_cast<CallBase>(U);
        if (!CB || CB->getCalledFunction() != F)
          continue;
        const Function *Caller = CB->getFunction();
        if (hasKnownBody(*Caller) && !Set.contains(Caller) &&
            makesCallerTriggerGC(*CB, AtAll))
          Add(Caller);
      }
    }
  }

  FunctionAnalysisManager &FAM;
  const GCFiles &GC;
  DenseSet<const Function *> CatchesRaise;
  DenseSet<const Function *> MayGCAtAll;
  DenseSet<const Function *> MayGCOnReturn;
};

// If Cmp compares A and W with icmp eq/ne and the "equal" edge of its branch
// dominates Base, returns W
Value *equalOperandDominating(ICmpInst &Cmp, Value *A, const DominatorTree &DT,
                              const Instruction &Base) {
  if (!Cmp.isEquality())
    return nullptr;
  Value *W = Cmp.getOperand(0) == A ? Cmp.getOperand(1) : Cmp.getOperand(0);
  if (isa<Constant>(W))
    return nullptr;
  for (User *U : Cmp.users()) {
    auto *Br = dyn_cast<BranchInst>(U);
    if (!Br || !Br->isConditional())
      continue;
    BasicBlock *EqualSucc =
        Br->getSuccessor(Cmp.getPredicate() == CmpInst::ICMP_EQ ? 0 : 1);
    if (DT.dominates(BasicBlockEdge(Br->getParent(), EqualSucc),
                     Base.getParent()))
      return W;
  }
  return nullptr;
}

// Whether V is known to be a constant (Qnil, Qfalse, ...) at C: C is
// dominated by the edge on which icmp eq V and the constant holds. A constant
// is not an object in the heap, so V need not be kept there (if (!result)
// result = rb_str_new(...) in rb_file_expand_path_internal).
bool isConstantAt(Value *V, const Instruction &C, const DominatorTree &DT) {
  for (User *U : V->users()) {
    auto *Cmp = dyn_cast<ICmpInst>(U);
    if (!Cmp || !Cmp->isEquality())
      continue;
    Value *W = Cmp->getOperand(0) == V ? Cmp->getOperand(1) : Cmp->getOperand(0);
    if (!isa<Constant>(W))
      continue;
    for (User *CU : Cmp->users()) {
      auto *Br = dyn_cast<BranchInst>(CU);
      if (!Br || !Br->isConditional())
        continue;
      BasicBlock *EqualSucc =
          Br->getSuccessor(Cmp->getPredicate() == CmpInst::ICMP_EQ ? 0 : 1);
      if (DT.dominates(BasicBlockEdge(Br->getParent(), EqualSucc),
                       C.getParent()))
        return true;
    }
  }
  return false;
}

// Whether Twin, a phi of the block of PN, takes what PN takes from every
// block PN takes a value not constant from, so that it is PN whenever PN is
// an object (as clang splits a variable into two phis, differing only where
// one is Qnil)
bool isTwinPhi(PHINode &PN, PHINode &Twin) {
  if (&Twin == &PN || Twin.getType() != PN.getType())
    return false;
  for (unsigned I = 0; I < PN.getNumIncomingValues(); ++I) {
    Value *In = PN.getIncomingValue(I);
    if (!isa<Constant>(In) &&
        Twin.getIncomingValueForBlock(PN.getIncomingBlock(I)) != In)
      return false;
  }
  return true;
}

// Collects the values that may have the same bits as v (v itself,
// inttoptr(v), its casts, GEPs with zero offset, and phis/selects merging v).
// If any of them is in a register or on the stack, the conservative GC marks
// v. A phi/select is v itself on the paths where v flows in, so if it is
// live, so is v. An interior pointer, such as RSTRING_PTR of an embedded
// string, does not get v marked.
//
// When DT and Base are given, a value W compared with v by icmp eq/ne is also
// an alias if the "equal" edge dominates Base, since the compiler may replace
// v with W there (equality propagation by GVN).
//
// A twin of a phi among them (see isTwinPhi) is one too: it is the phi
// whenever the phi is an object.
//
// Without WithConstantMerges, a phi/select merging a constant (orig = c ? v :
// Qnil) is left out, with the values made from it: it is v only on some paths,
// so that it being live does not tell that v is.
SmallPtrSet<Value *, 8> collectValueAliases(Value *V,
                                            const DominatorTree *DT = nullptr,
                                            const Instruction *Base = nullptr,
                                            bool WithConstantMerges = true) {
  auto MergesConstant = [](User *U) {
    if (auto *SI = dyn_cast<SelectInst>(U))
      return isa<Constant>(SI->getTrueValue()) ||
             isa<Constant>(SI->getFalseValue());
    if (auto *PN = dyn_cast<PHINode>(U))
      return any_of(PN->incoming_values(),
                    [](Value *In) { return isa<Constant>(In); });
    return false;
  };
  SmallPtrSet<Value *, 8> Aliases;
  SmallVector<Value *, 8> Worklist{V};
  while (!Worklist.empty()) {
    Value *A = Worklist.pop_back_val();
    if (!Aliases.insert(A).second)
      continue;
    // A constant given is not an object (and has no uses to follow)
    if (auto *CB = dyn_cast<CallBase>(A); CB && returnsFirstArgument(*CB) &&
                                          !isa<Constant>(CB->getArgOperand(0)))
      Worklist.push_back(CB->getArgOperand(0));
    if (auto *PN = dyn_cast<PHINode>(A))
      for (PHINode &Twin : PN->getParent()->phis())
        if (isTwinPhi(*PN, Twin))
          Worklist.push_back(&Twin);
    for (User *U : A->users()) {
      if (!WithConstantMerges && MergesConstant(U))
        continue;
      if (isa<IntToPtrInst, PtrToIntInst, BitCastInst, AddrSpaceCastInst,
              PHINode>(U))
        Worklist.push_back(U);
      else if (auto *SI = dyn_cast<SelectInst>(U);
               SI && SI->getCondition() != A)
        Worklist.push_back(SI);
      else if (auto *GEP = dyn_cast<GetElementPtrInst>(U);
               GEP && GEP->hasAllZeroIndices())
        Worklist.push_back(GEP);
      else if (auto *CB = dyn_cast<CallBase>(U);
               CB && returnsFirstArgument(*CB) && CB->getArgOperand(0) == A)
        Worklist.push_back(CB);
      else if (auto *Cmp = dyn_cast<ICmpInst>(U); Cmp && DT && Base)
        if (Value *W = equalOperandDominating(*Cmp, A, *DT, *Base))
          Worklist.push_back(W);
    }
  }
  return Aliases;
}

// The aliases of v computed before v: the values v is made from as is
// (v = rb_io_taint_check(x)), and those made from them as is without v. They
// are v at C only if C is reached from v without computing them again: in a
// loop, x computed again before C is a new value, not the v of the previous
// iteration. A phi of x is computed again on entering its block; if it takes
// the v of the previous iteration (x = phi [v, ...]), it is still v there,
// but is taken as a new value, which may only keep a false report.
SmallPtrSet<Value *, 8> collectOrigins(Value *V, const DominatorTree &DT) {
  SmallPtrSet<Value *, 8> Origins;
  auto *Def = dyn_cast<Instruction>(V);
  if (!Def)
    return Origins;
  SmallVector<Value *, 8> Worklist;
  for (auto *CB = dyn_cast<CallBase>(V); CB && returnsFirstArgument(*CB);
       CB = dyn_cast<CallBase>(CB->getArgOperand(0)))
    Worklist.push_back(CB->getArgOperand(0));
  while (!Worklist.empty()) {
    Value *A = Worklist.pop_back_val();
    auto *I = dyn_cast<Instruction>(A);
    if (!I || I == Def || DT.dominates(Def, I) || !Origins.insert(A).second)
      continue;
    for (User *U : A->users())
      if (isa<IntToPtrInst, PtrToIntInst, BitCastInst, AddrSpaceCastInst>(U))
        Worklist.push_back(U);
      else if (auto *GEP = dyn_cast<GetElementPtrInst>(U);
               GEP && GEP->hasAllZeroIndices())
        Worklist.push_back(GEP);
      else if (auto *CB = dyn_cast<CallBase>(U);
               CB && returnsFirstArgument(*CB) && CB->getArgOperand(0) == A)
        Worklist.push_back(CB);
  }
  return Origins;
}

// Collects the candidate stack slots (allocas) that may hold v. A variable
// whose address is taken by RB_GC_GUARD(v) lives in an alloca, so v is stored
// to it or loaded from it. For a phi, only the slots common to all incoming
// values hold it. A constant incoming value (Qnil, ...) is not an object in
// the heap, so it imposes no condition (constants also have no use lists).
SmallPtrSet<AllocaInst *, 4> collectSlots(Value *V, unsigned Depth = 0) {
  SmallPtrSet<AllocaInst *, 4> Slots;
  if (auto *LI = dyn_cast<LoadInst>(V); LI && !LI->isVolatile())
    if (auto *AI = dyn_cast<AllocaInst>(LI->getPointerOperand()))
      Slots.insert(AI);
  for (User *U : V->users())
    if (auto *SI = dyn_cast<StoreInst>(U); SI && SI->getValueOperand() == V)
      if (auto *AI = dyn_cast<AllocaInst>(SI->getPointerOperand()))
        Slots.insert(AI);
  if (auto *PN = dyn_cast<PHINode>(V); PN && Depth < 4) {
    std::optional<SmallPtrSet<AllocaInst *, 4>> Common;
    for (Value *In : PN->incoming_values()) {
      if (In == PN || isa<Constant>(In))
        continue;
      auto InSlots = collectSlots(In, Depth + 1);
      if (!Common) {
        Common = InSlots;
        continue;
      }
      SmallVector<AllocaInst *, 4> Gone;
      for (AllocaInst *S : *Common)
        if (!InSlots.contains(S))
          Gone.push_back(S);
      for (AllocaInst *S : Gone)
        Common->erase(S);
    }
    if (Common)
      Slots.insert(Common->begin(), Common->end());
  }
  return Slots;
}

// Whether W is merged with v by a phi/select. If so, on the paths storing W to
// the slot the pointer in use is also made from W (the variable was reassigned,
// as in x = rb_str_new(...)).
bool mergesWith(Value *W, const SmallPtrSet<Value *, 8> &Aliases) {
  if (isa<Constant>(W))
    return false;
  for (Value *A : collectValueAliases(W))
    if (isa<PHINode, SelectInst>(A) && Aliases.contains(A))
      return true;
  return false;
}

// Whether an asm may store to the memory its argument ArgNo points to: it is
// a memory output ("=*m"), or the asm clobbers memory. RB_GC_GUARD passes it
// as a memory input ("*m").
bool asmMayStoreThrough(const CallBase &CB, unsigned ArgNo) {
  auto *IA = cast<InlineAsm>(CB.getCalledOperand());
  unsigned Arg = 0;
  bool Written = false;
  for (const InlineAsm::ConstraintInfo &CI : IA->ParseConstraints()) {
    if (CI.Type == InlineAsm::isClobber) {
      if (is_contained(CI.Codes, "{memory}"))
        return true;
      continue;
    }
    // A direct output is the result of the call, not an argument
    if (CI.Type == InlineAsm::isOutput && !CI.isIndirect)
      continue;
    if (CI.Type == InlineAsm::isLabel)
      continue;
    if (Arg++ == ArgNo)
      Written = CI.Type == InlineAsm::isOutput;
  }
  return Written;
}

// Whether the alloca H, holding addresses, is accessed only by loads from it
// and stores to it (and an asm only reading it, as by RB_GC_GUARD): otherwise
// a call receiving its address, or a store through a copy of it, may store
// another address there.
bool isPrivateHolder(const AllocaInst *H) {
  return all_of(H->uses(), [&](const Use &U) {
    const User *Usr = U.getUser();
    if (auto *LI = dyn_cast<LoadInst>(Usr))
      return LI->getPointerOperand() == H;
    if (auto *SI = dyn_cast<StoreInst>(Usr))
      return SI->getPointerOperand() == H;
    if (auto *CB = dyn_cast<CallBase>(Usr)) {
      if (CB->isInlineAsm())
        return CB->isArgOperand(&U) &&
               !asmMayStoreThrough(*CB, CB->getArgOperandNo(&U));
      return CB->isLifetimeStartOrEnd() || isa<DbgInfoIntrinsic>(CB);
    }
    return false;
  });
}

// Returns the slot that the pointer points to. RB_GC_GUARD(v) = ... stores
// through a pointer loaded from another alloca that holds the address of the
// slot.
AllocaInst *resolveSlot(Value *Ptr, unsigned Depth = 0) {
  if (auto *AI = dyn_cast<AllocaInst>(Ptr))
    return AI;
  auto *LI = dyn_cast<LoadInst>(Ptr);
  if (!LI || Depth >= 4 || !isa<AllocaInst>(LI->getPointerOperand()) ||
      !isPrivateHolder(cast<AllocaInst>(LI->getPointerOperand())))
    return nullptr;
  AllocaInst *Found = nullptr;
  for (User *U : LI->getPointerOperand()->users()) {
    auto *SI = dyn_cast<StoreInst>(U);
    if (!SI || SI->getPointerOperand() != LI->getPointerOperand())
      continue;
    AllocaInst *Slot = resolveSlot(SI->getValueOperand(), Depth + 1);
    if (!Slot || (Found && Found != Slot))
      return nullptr;
    Found = Slot;
  }
  return Found;
}

// The stores to the slot, including ones through pointers to it
SmallVector<StoreInst *, 8> storesTo(AllocaInst *Slot);

// The calls that may store to the slot, when they return
SmallVector<CallBase *, 4> callsWritingTo(AllocaInst *Slot);

// Whether the stores to the slot may not all be known: its address is held
// deeper than followed, or stored to memory other than an alloca
bool hasUnknownStores(AllocaInst *Slot);

// Whether the slot may be overwritten with a value other than v between From
// and C. A store reached only through the definition of A again (in a loop)
// is followed by a new A, so it does not count.
bool mayBeOverwrittenBetween(AllocaInst *Slot, const Value *A,
                             const Instruction *From,
                             const SmallPtrSet<Value *, 8> &Aliases,
                             Instruction *C, const Reachability &R) {
  if (hasUnknownStores(Slot))
    return true;
  for (StoreInst *SI : storesTo(Slot)) {
    if (SI == From)
      continue;
    Value *W = SI->getValueOperand();
    if (Aliases.contains(W) || mergesWith(W, Aliases))
      continue;
    if (R.reachesAfterWithSameValue(A, From, SI) &&
        R.reachesAfterWithSameValue(A, SI, C))
      return true;
  }
  // A call storing to the slot does so when it returns, so C itself does so
  // after GC, which counts only when C is reached again (in a loop)
  for (CallBase *CB : callsWritingTo(Slot))
    if (CB != From && R.reachesAfterWithSameValue(A, From, CB) &&
        R.reachesAfterWithSameValue(A, CB, C))
      return true;
  return false;
}

// Whether the slot may be overwritten with a value other than v between the
// definition of v and C
bool mayBeOverwrittenBefore(AllocaInst *Slot, Value *V,
                            const SmallPtrSet<Value *, 8> &Aliases,
                            Instruction *C, const Reachability &R) {
  Instruction *Def = dyn_cast<Instruction>(V);
  if (!Def)
    Def = &*C->getFunction()->getEntryBlock().getFirstInsertionPt();
  return mayBeOverwrittenBetween(Slot, V, Def, Aliases, C, R);
}

// Whether To may be reached from the definition of X without X stored to the
// slot (with the same bits), so that the slot still has what it had before
// (orig = Qnil, then orig = v on one path only). A value loaded from the slot
// is there already. For a phi, the slot holds the value the phi takes when
// each incoming value is in the slot at the end of its incoming block (str =
// rb_obj_as_string(str) and so on, each stored as assigned). A constant (or
// any value not defined by an instruction) is not checked: a constant
// incoming value is not an object, so it does not matter.
bool mayBeReachedWithoutStore(AllocaInst *Slot, Value *X, const Instruction *To,
                              const Reachability &R, unsigned Depth = 0) {
  auto *Def = dyn_cast<Instruction>(X);
  if (!Def)
    return false;
  if (auto *LI = dyn_cast<LoadInst>(X); LI && LI->getPointerOperand() == Slot)
    return false;
  SmallPtrSet<const Instruction *, 8> Stores;
  for (Value *A : collectValueAliases(X, nullptr, nullptr,
                                      /*WithConstantMerges=*/false))
    for (User *U : A->users())
      if (auto *SI = dyn_cast<StoreInst>(U);
          SI && SI->getValueOperand() == A && SI->getPointerOperand() == Slot)
        Stores.insert(SI);
  if (!R.reachesAvoiding(Def, To, Stores))
    return false;
  auto *PN = dyn_cast<PHINode>(X);
  if (!PN || Depth >= 4)
    return true;
  for (unsigned I = 0; I < PN->getNumIncomingValues(); ++I) {
    Value *In = PN->getIncomingValue(I);
    if (In == PN)
      continue;
    if (mayBeReachedWithoutStore(Slot, In,
                                 PN->getIncomingBlock(I)->getTerminator(), R,
                                 Depth + 1))
      return true;
  }
  return false;
}

// Collects the slot and the values pointing to it. RB_GC_GUARD(v) stores the
// address of the slot to another alloca and refers to it from an asm and a
// volatile load.
SmallPtrSet<Value *, 8> collectHolders(Value *Slot) {
  SmallPtrSet<Value *, 8> Holders;
  SmallVector<Value *, 8> Worklist{Slot};
  while (!Worklist.empty()) {
    Value *H = Worklist.pop_back_val();
    if (!Holders.insert(H).second)
      continue;
    for (User *U : H->users()) {
      if (auto *SI = dyn_cast<StoreInst>(U);
          SI && SI->getValueOperand() == H &&
          isa<AllocaInst>(SI->getPointerOperand()))
        Worklist.push_back(SI->getPointerOperand());
      else if (auto *LI = dyn_cast<LoadInst>(U);
               LI && LI->getType()->isPointerTy())
        Worklist.push_back(LI);
    }
  }
  return Holders;
}


// Whether the address of the slot escapes (is passed to an asm or a call, or
// stored to memory). RB_GC_GUARD(v) passes it to an asm. The address may be
// passed through GEPs, phis and selects (mem = tmpargs in rb_struct_new).
bool isEscaped(AllocaInst *Slot) {
  auto Holders = collectHolders(Slot);
  SmallVector<Value *, 8> Worklist(Holders.begin(), Holders.end());
  SmallPtrSet<Value *, 8> Seen;
  while (!Worklist.empty()) {
    Value *H = Worklist.pop_back_val();
    if (!Seen.insert(H).second)
      continue;
    for (User *U : H->users()) {
      if (auto *CB = dyn_cast<CallBase>(U);
          CB && CB->hasArgument(H) && !CB->isLifetimeStartOrEnd())
        return true;
      if (auto *SI = dyn_cast<StoreInst>(U);
          SI && SI->getValueOperand() == H &&
          !isa<AllocaInst>(SI->getPointerOperand()))
        return true;
      if (isa<GetElementPtrInst, PHINode, SelectInst, BitCastInst,
              AddrSpaceCastInst>(U))
        Worklist.push_back(U);
      // As an integer (rb_protect(func, (VALUE)&v, &state)), passed to a call
      // or stored to memory
      if (isa<PtrToIntInst>(U) && any_of(U->users(), [&](User *IU) {
            return isa<CallBase>(IU) ||
                   (isa<StoreInst>(IU) &&
                    cast<StoreInst>(IU)->getValueOperand() == U);
          }))
        return true;
    }
  }
  return false;
}

// Whether the slot stays in memory, rather than being promoted to registers:
// its address escapes, or it is accessed with volatile loads or stores, as by
// rb_string_value(volatile VALUE *) inlined in string.c. What is stored there
// then stays on the stack until the slot is overwritten.
// A slot whose stores may not all be known is not taken to hold anything.
bool isInMemory(AllocaInst *Slot) {
  if (hasUnknownStores(Slot))
    return false;
  if (isEscaped(Slot))
    return true;
  return any_of(Slot->users(), [](User *U) {
    if (auto *LI = dyn_cast<LoadInst>(U))
      return LI->isVolatile();
    if (auto *SI = dyn_cast<StoreInst>(U))
      return SI->isVolatile();
    return false;
  });
}

// The functions of CRuby that only read through argv (const VALUE *argv),
// unknown to LLVM where declared but not defined, with the position of argv.
// Not rb_scan_args, which stores to the pointers after the format.
std::optional<unsigned> argvPosition(const Function *F) {
  static const StringMap<unsigned> Positions = {
      // include/ruby
      {"rb_ary_aref", 1}, {"rb_ary_cat", 1}, {"rb_ary_new_from_values", 1},
      {"rb_block_call", 3}, {"rb_block_call_kw", 3}, {"rb_call_super", 1},
      {"rb_call_super_kw", 1}, {"rb_check_funcall", 3},
      {"rb_check_funcall_kw", 3}, {"rb_class_new_instance", 1},
      {"rb_class_new_instance_kw", 1}, {"rb_class_new_instance_pass_kw", 1},
      {"rb_enumeratorize", 3}, {"rb_enumeratorize_with_size", 3},
      {"rb_enumeratorize_with_size_kw", 3}, {"rb_enum_values_pack", 1},
      {"rb_fiber_resume", 2}, {"rb_fiber_resume_kw", 2},
      {"rb_fiber_transfer", 2}, {"rb_fiber_transfer_kw", 2},
      {"rb_fiber_yield", 1}, {"rb_fiber_yield_kw", 1}, {"rb_f_sprintf", 1},
      {"rb_funcall_passing_block", 3}, {"rb_funcall_passing_block_kw", 3},
      {"rb_funcallv", 3}, {"rb_funcallv_kw", 3}, {"rb_funcallv_public", 3},
      {"rb_funcallv_public_kw", 3}, {"rb_funcall_with_block", 3},
      {"rb_funcall_with_block_kw", 3}, {"rb_get_values_at", 3},
      {"rb_hash_bulk_insert", 1}, {"rb_io_print", 1}, {"rb_io_printf", 1},
      {"rb_io_puts", 1}, {"rb_make_exception", 1}, {"rb_method_call", 1},
      {"rb_method_call_kw", 1}, {"rb_method_call_with_block", 1},
      {"rb_method_call_with_block_kw", 1}, {"rb_obj_call_init", 2},
      {"rb_obj_call_init_kw", 2}, {"rb_proc_call_with_block", 2},
      {"rb_proc_call_with_block_kw", 2}, {"rb_str_format", 1},
      {"rb_yield_values2", 1}, {"rb_yield_values_kw", 1},
      // internal
      {"rb_ary_hash_values", 1}, {"rb_ary_last", 1},
      {"rb_ary_tmp_new_from_values", 2}, {"rb_block_call2", 3},
      {"rb_check_block_call", 3}, {"rb_check_funcall_basic_kw", 4},
      {"rb_check_funcall_default", 3}, {"rb_ec_ary_new_from_values", 2},
      {"rb_funcallv_uncached", 3}, {"rb_hash_bulk_insert_into_st_table", 1},
      {"rb_hash_new_with_bulk_insert", 1}, {"rb_reg_new_from_values", 1},
      {"rb_str_concat_literals", 1}, {"rb_str_format_ary", 1},
      {"rb_sym_proc_call", 2}, {"rb_vm_invoke_proc", 3}};
  if (!F)
    return std::nullopt;
  if (auto It = Positions.find(F->getName()); It != Positions.end())
    return It->second;
  return std::nullopt;
}

// RB_GC_GUARD without asm calls these with the address of the slot, which
// they do not store through, and they return it
bool isGuardFunction(const Function *F) {
  return F && (F->getName() == "rb_gc_guarded_ptr_val" ||
               F->getName() == "rb_gc_guarded_ptr");
}

// The stores and the calls that may store over the VALUE at the start of the
// slot. Its address is followed through GEPs (with the offset from the slot,
// unknown once it is not a constant or differs between merged paths), phis,
// selects and casts, as an integer (rb_protect(func, (VALUE)&v, &state)) to
// calls and back to a pointer, and through allocas holding it (by RB_GC_GUARD,
// or a pointer variable): a value loaded from one of these is the address
// again, but a value loaded from the slot itself is v. A store is exact when
// it writes the whole VALUE through an address that is only of the slot;
// otherwise it may write elsewhere (a holder taking &s or &other by the path).
// A call receiving the address stores there unless it is an asm (RB_GC_GUARD),
// or only reads the argument (readonly, or argv of argvPosition).
struct SlotUses {
  MapVector<StoreInst *, bool> Stores; // with whether it is exact
  SmallSetVector<CallBase *, 4> Calls;
  // The instructions computing an address of the slot (Level 0)
  SmallSetVector<Instruction *, 8> Addresses;
  // Whether holders deeper than followed were left out
  bool Incomplete = false;
};

// Whether the alloca H holds only what one store puts there, so that a
// value loaded from it is that one (an address of the slot only)
bool holdsOnlyOneValue(const Value *H) {
  auto *AI = dyn_cast<AllocaInst>(H);
  if (!AI || !isPrivateHolder(AI))
    return false;
  const Value *Stored = nullptr;
  for (const User *U : AI->users())
    if (auto *SI = dyn_cast<StoreInst>(U)) {
      if (Stored && Stored != SI->getValueOperand())
        return false;
      Stored = SI->getValueOperand();
    }
  return true;
}

// The depth of holders followed: a holder of the address of a holder ...
constexpr unsigned MaxHolderLevel = 4;
// The operations followed on an address as an integer
constexpr unsigned MaxIntegerDepth = 8;

SlotUses computeSlotUses(AllocaInst *Slot) {
  const DataLayout &DL = Slot->getDataLayout();
  const int64_t ValueSize = DL.getPointerSize();
  // An address of the slot (Level 0), or of an alloca holding addresses of the
  // level below (a holder), with the offset of the address of the slot it
  // leads to, and whether it leads to the slot only. For a holder, also the
  // alloca it points into (Root) and the offset there (HOff), when known.
  struct Addr {
    Value *V;
    unsigned Level;
    std::optional<int64_t> Off;
    bool Only;
    std::optional<int64_t> HOff;
    AllocaInst *Root;
  };
  // The offsets in each holder where addresses of the level below are stored
  // (unknown as nullopt), found so far
  DenseMap<std::pair<const AllocaInst *, unsigned>,
           SmallVector<std::optional<int64_t>, 2>>
      HolderOffsets;
  bool OffsetsChanged;
  SlotUses Uses;
  SmallVector<Addr, 16> Worklist;
  DenseMap<std::pair<Value *, unsigned>, Addr> Seen;
  // Weakens S, the information found before on a value, by A found now:
  // what differs becomes unknown. Returns whether S changed.
  auto Merge = [](Addr &S, const Addr &A) {
    bool Changed = false;
    if (S.Off && S.Off != A.Off) {
      S.Off.reset();
      Changed = true;
    }
    if (S.Only && !A.Only) {
      S.Only = false;
      Changed = true;
    }
    if (S.HOff && S.HOff != A.HOff) {
      S.HOff.reset();
      Changed = true;
    }
    if (S.Root && S.Root != A.Root) {
      S.Root = nullptr;
      Changed = true;
    }
    return Changed;
  };
  auto Push = [&](Addr A) {
    if (A.Level > MaxHolderLevel) {
      // A holder too deep is left out, which matters only if it is used
      // other than being stored to
      if (any_of(A.V->users(), [&](User *U) {
            auto *SI = dyn_cast<StoreInst>(U);
            auto *II = dyn_cast<IntrinsicInst>(U);
            return !(SI && SI->getPointerOperand() == A.V) &&
                   !(II && (II->isLifetimeStartOrEnd() ||
                            isa<DbgInfoIntrinsic>(II)));
          }))
        Uses.Incomplete = true;
      return;
    }
    if (auto *I = dyn_cast<Instruction>(A.V);
        I && A.Level == 0 && A.V != Slot)
      Uses.Addresses.insert(I);
    auto [It, New] = Seen.try_emplace({A.V, A.Level}, A);
    if (!New) {
      if (!Merge(It->second, A))
        return;
      A = It->second;
    }
    Worklist.push_back(A);
  };
  // Whether a write of Size bytes (unknown for a call) at Off may reach v
  auto Overlaps = [&](std::optional<int64_t> Off,
                      std::optional<uint64_t> Size) {
    if (!Off)
      return true;
    if (*Off >= ValueSize)
      return false;
    return !Size || *Off + int64_t(*Size) > 0;
  };
  // Whether a load of Size bytes through the holder address A may read an
  // address stored there
  auto ReadsStored = [&](const Addr &A, uint64_t Size) {
    if (!A.Root || !A.HOff)
      return true;
    auto It = HolderOffsets.find({A.Root, A.Level});
    if (It == HolderOffsets.end())
      return false;
    return any_of(It->second, [&](std::optional<int64_t> At) {
      return !At ||
             (*At < *A.HOff + int64_t(Size) && *A.HOff < *At + ValueSize);
    });
  };
  // A call receiving an address of Level. Only for the address of the slot
  // itself, reading through it does not store there: through the address of
  // a holder, it may read the address of the slot and store through that.
  auto AddCall = [&](CallBase *CB, Use &U, unsigned Level) {
    if (!CB->isArgOperand(&U) || CB->isLifetimeStartOrEnd() ||
        isa<DbgInfoIntrinsic>(CB))
      return;
    unsigned ArgNo = CB->getArgOperandNo(&U);
    if (CB->isInlineAsm()) {
      if (asmMayStoreThrough(*CB, ArgNo))
        Uses.Calls.insert(CB);
      return;
    }
    if (Level == 0 &&
        ((U->getType()->isPointerTy() && CB->onlyReadsMemory(ArgNo)) ||
         argvPosition(CB->getCalledFunction()) == ArgNo ||
         isGuardFunction(CB->getCalledFunction())))
      return;
    Uses.Calls.insert(CB);
  };
  // Addresses of Level - 1 put at Q (stored there, or copied by memcpy with
  // the offset unknown): the allocas Q may point into (also a field of a
  // struct, one chosen by a select, or one a pointer variable holds the
  // address of only) hold them at the offset of Q there. Put in other memory,
  // they are not followed, and the slot is not taken to hold anything.
  auto PutInHolders = [&](Value *Q, unsigned Level, std::optional<int64_t> Off,
                          bool Only, bool OffsetKnown) {
    SmallVector<const Value *, 4> Objects;
    getUnderlyingObjects(Q, Objects);
    for (const Value *O : Objects) {
      auto *H = dyn_cast<AllocaInst>(const_cast<Value *>(O));
      if (!H)
        H = resolveSlot(const_cast<Value *>(O));
      if (!H) {
        Uses.Incomplete = true;
        continue;
      }
      APInt Delta(DL.getIndexTypeSizeInBits(Q->getType()), 0);
      std::optional<int64_t> At;
      if (OffsetKnown && Q->stripAndAccumulateConstantOffsets(DL, Delta, true) == O)
        At = Delta.getSExtValue();
      auto &Offsets = HolderOffsets[{H, Level}];
      if (!is_contained(Offsets, At)) {
        Offsets.push_back(At);
        OffsetsChanged = true;
      }
      Push({H, Level, Off, Only && Q == H && Objects.size() == 1, int64_t(0),
            H});
    }
  };
  auto AddHolder = [&](Value *Q, const Addr &A, bool Only) {
    PutInHolders(Q, A.Level + 1, A.Off, Only, true);
  };
  // An address of Level converted to the integer Int: it may reach calls (as
  // the data of a callback), be converted back, or be stored to an alloca
  // Computed on (tagged, or with an offset, also around a loop), it is
  // followed the same way with the offset unknown, up to MaxIntegerDepth
  // operations. Compared or returned, it stores nothing. Any other use is not
  // followed, and the slot is not taken to hold anything. An integer reached
  // again is followed again only if what is known of it is weakened, so that
  // the addresses it is converted back to do not keep an offset of the first
  // path (a phi of the slot and the slot + 8), or if it is reached by fewer
  // operations. One reached by too many is checked when the walk is done: it
  // counts only if it was not followed by a shorter path, so that the result
  // does not depend on the order of the paths.
  struct IntegerSeen {
    Addr Info;
    unsigned Depth;
  };
  DenseMap<std::pair<Value *, unsigned>, IntegerSeen> IntegersSeen;
  SmallVector<std::pair<Value *, unsigned>, 4> TooDeep;
  std::function<void(Value *, const Addr &, unsigned)> FollowInteger =
      [&](Value *Int, const Addr &A, unsigned Depth) {
        for (Use &IU : Int->uses()) {
          User *IUsr = IU.getUser();
          if (auto *CB = dyn_cast<CallBase>(IUsr))
            AddCall(CB, IU, A.Level);
          else if (isa<IntToPtrInst>(IUsr))
            Push({IUsr, A.Level, A.Off, false, A.HOff, A.Root});
          else if (auto *SI = dyn_cast<StoreInst>(IUsr)) {
            if (SI->getValueOperand() == Int)
              AddHolder(SI->getPointerOperand(), A, false);
          }
          else if (isa<ICmpInst, ReturnInst>(IUsr))
            continue;
          else if (isa<BinaryOperator, CastInst, PHINode, SelectInst,
                       FreezeInst>(IUsr)) {
            // A freeze or a cast keeps the value, and is not counted
            bool Same = isa<FreezeInst, BitCastInst>(IUsr);
            Addr R{IUsr, A.Level, Same ? A.Off : std::nullopt, false,
                   Same ? A.HOff : std::nullopt, Same ? A.Root : nullptr};
            unsigned NewDepth = Same ? Depth : Depth + 1;
            std::pair<Value *, unsigned> Key{IUsr, A.Level};
            if (NewDepth > MaxIntegerDepth) {
              TooDeep.push_back(Key);
              continue;
            }
            auto [It, New] = IntegersSeen.try_emplace(Key, IntegerSeen{R, NewDepth});
            if (!New) {
              bool Changed = Merge(It->second.Info, R);
              if (NewDepth < It->second.Depth) {
                It->second.Depth = NewDepth;
                Changed = true;
              }
              if (!Changed)
                continue;
              R = It->second.Info;
            }
            FollowInteger(IUsr, R, NewDepth);
          }
          else
            Uses.Incomplete = true;
        }
      };
  // A holder found later may have addresses stored at offsets not known when
  // loads from it were checked, so the walk is repeated until no new offset
  // is found
  do {
    OffsetsChanged = false;
    Uses = SlotUses();
    Seen.clear();
    Worklist.clear();
    IntegersSeen.clear();
    TooDeep.clear();
    Push({Slot, 0, int64_t(0), true, std::nullopt, nullptr});
    while (!Worklist.empty()) {
      Addr A = Worklist.pop_back_val();
      for (Use &U : A.V->uses()) {
        User *Usr = U.getUser();
        if (auto *GEP = dyn_cast<GetElementPtrInst>(Usr)) {
          if (GEP->getPointerOperand() != A.V)
            continue;
          APInt Delta(DL.getIndexTypeSizeInBits(GEP->getType()), 0);
          bool Constant = GEP->accumulateConstantOffset(DL, Delta);
          Addr G = A;
          G.V = GEP;
          // The offset from the slot, or from the holder
          std::optional<int64_t> &Moved = A.Level == 0 ? G.Off : G.HOff;
          if (Moved && Constant)
            Moved = *Moved + Delta.getSExtValue();
          else
            Moved.reset();
          Push(G);
        }
        else if (isa<PHINode, SelectInst>(Usr)) {
          if (auto *Sel = dyn_cast<SelectInst>(Usr);
              Sel && Sel->getCondition() == A.V)
            continue;
          Push({Usr, A.Level, A.Off, false, A.HOff, A.Root});
        }
        else if (isa<BitCastInst, AddrSpaceCastInst, FreezeInst>(Usr))
          Push({Usr, A.Level, A.Off, A.Only, A.HOff, A.Root});
        else if (isa<PtrToIntInst>(Usr))
          FollowInteger(Usr, A, 0);
        else if (auto *SI = dyn_cast<StoreInst>(Usr)) {
          if (SI->getPointerOperand() == A.V && A.Level == 0) {
            uint64_t Size =
                DL.getTypeStoreSize(SI->getValueOperand()->getType());
            if (!Overlaps(A.Off, Size))
              continue;
            bool Exact = A.Only && A.Off == 0 && int64_t(Size) == ValueSize;
            auto [It, New] = Uses.Stores.insert({SI, Exact});
            if (!New)
              It->second &= Exact;
          }
          // Stored to an alloca, which then holds the address
          else if (SI->getValueOperand() == A.V)
            AddHolder(SI->getPointerOperand(), A, A.Only);
        }
        else if (auto *LI = dyn_cast<LoadInst>(Usr)) {
          // From a holder, where an address of the level below is stored:
          // that address, as a pointer or an integer. Only of the slot if the
          // holder holds nothing else.
          if (A.Level == 0 || LI->getPointerOperand() != A.V ||
              !ReadsStored(A, DL.getTypeStoreSize(LI->getType())))
            continue;
          Addr Below{LI,     A.Level - 1,  A.Off,
                     A.Only && holdsOnlyOneValue(A.V), std::nullopt, nullptr};
          if (LI->getType()->isPointerTy())
            Push(Below);
          else if (LI->getType()->isIntegerTy())
            FollowInteger(LI, Below, 0);
        }
        else if (auto *MT = dyn_cast<MemTransferInst>(Usr);
                 MT && A.Level > 0) {
          // A copy of the holder (memcpy) holds the same addresses, at an
          // offset not known; a copy over it puts no address of the slot
          if (MT->getRawSource() == A.V)
            PutInHolders(MT->getRawDest(), A.Level, A.Off, false, false);
        }
        else if (isa<MemSetInst>(Usr) && A.Level > 0)
          continue;
        else if (auto *CB = dyn_cast<CallBase>(Usr)) {
          // A call returning the address it receives, as the functions of
          // RB_GC_GUARD without asm (RB_GC_GUARD(v) = other stores through it)
          if (CB->getReturnedArgOperand() == A.V ||
              ((returnsFirstArgument(*CB) ||
                isGuardFunction(CB->getCalledFunction())) &&
               CB->arg_size() > 0 && CB->getArgOperand(0) == A.V &&
               CB->getType()->isPointerTy()))
            Push({CB, A.Level, A.Off, A.Only, A.HOff, A.Root});
          if (A.Level == 0 && !Overlaps(A.Off, std::nullopt))
            continue;
          AddCall(CB, U, A.Level);
        }
        // Compared, or returned, it stores nothing. Any other use (a cmpxchg,
        // an atomicrmw, an aggregate, ...) is not followed, and the slot is
        // not taken to hold anything.
        else if (!isa<ICmpInst, ReturnInst>(Usr))
          Uses.Incomplete = true;
      }
    }
    // Only an operation (counted) is reached too deep, and what is known of
    // it then is as little as of any operation, so it is enough that it was
    // followed by a shorter path
    for (const auto &Key : TooDeep)
      if (!IntegersSeen.count(Key))
        Uses.Incomplete = true;
  } while (OffsetsChanged);
  return Uses;
}

// The results of computeSlotUses, kept while a run of the pass on a module
// (which does not change the IR) holds an instance: the functions asking for
// them are called deep inside the analyses, so they find the one of the run
// through Current instead of being given it.
class SlotUsesCache {
public:
  SlotUsesCache() {
    assert(!Current && "a run of the pass already holds a SlotUsesCache");
    Current = this;
  }
  ~SlotUsesCache() { Current = nullptr; }
  SlotUsesCache(const SlotUsesCache &) = delete;
  SlotUsesCache &operator=(const SlotUsesCache &) = delete;

  static const SlotUses &get(AllocaInst *Slot) {
    assert(Current && "slot uses asked for outside a run of the pass");
    auto &Uses = Current->Uses;
    auto It = Uses.find(Slot);
    if (It == Uses.end())
      It = Uses.try_emplace(Slot, computeSlotUses(Slot)).first;
    return It->second;
  }

private:
  static inline SlotUsesCache *Current = nullptr;
  DenseMap<const AllocaInst *, SlotUses> Uses;
};

const SlotUses &collectSlotUses(AllocaInst *Slot) {
  return SlotUsesCache::get(Slot);
}

bool hasUnknownStores(AllocaInst *Slot) {
  return collectSlotUses(Slot).Incomplete;
}

SmallVector<StoreInst *, 8> storesTo(AllocaInst *Slot) {
  SmallVector<StoreInst *, 8> Stores;
  for (auto &[SI, Exact] : collectSlotUses(Slot).Stores)
    Stores.push_back(SI);
  return Stores;
}

SmallVector<CallBase *, 4> callsWritingTo(AllocaInst *Slot) {
  const auto &Calls = collectSlotUses(Slot).Calls;
  return SmallVector<CallBase *, 4>(Calls.begin(), Calls.end());
}

// The pointer P is computed from by GEPs, at any indices
Value *stripGEPs(Value *P) {
  while (auto *GEP = dyn_cast<GEPOperator>(P))
    P = GEP->getPointerOperand();
  return P;
}

// Whether v is in one of the stack slots holding it whenever C is executed
// after v is defined. For a slot whose address has escaped, the compiler must
// assume that later calls may read it, so it cannot remove or delay stores to
// it (nor volatile stores). Unless the slot is overwritten or its lifetime
// ends afterwards, v stored there is on the stack at C. This is why
// RB_GC_GUARD(v) protects v wherever it is placed, as long as v is not
// reassigned and the slot lives. A value loaded from such a slot is in it when
// loaded (e.g. v after FilePathValue(v)).
//
// This follows the paths from the definition of v, tracking the slots that
// hold v, and fails if C is reached with none. On a path where v is not
// stored, the slot holds another value; v may be kept in different slots on
// different paths (link and link_orig in realpath_rec of CRuby). A path that
// executes the definition of v again ends there, since it then makes a new
// value (in the next iteration of a loop).
//
// The paths are followed once for v, recording for each call reached whether
// it may be reached with v in no slot.
enum : uint8_t { CallReached = 1, CallReachedOutOfSlots = 2 };
using SlotScan = DenseMap<const Instruction *, uint8_t>;

SlotScan scanSlots(Value *A, const SmallPtrSet<Value *, 8> &Aliases) {
  SlotScan Result;
  // The state of a path has a bit for each slot, set while the slot holds v,
  // and a bit for each load copying a slot (link_orig = link, which loads link
  // from its slot and stores it), set if the loaded value is v. The content of
  // the slot is taken when it is loaded, as the slot may change before the
  // store. Beyond the limits, slots and copies are not tracked, so v there
  // does not count, but the other slots still do.
  constexpr unsigned MaxSlots = 32, MaxCopies = 32;
  SmallVector<AllocaInst *, 4> Slots;
  auto IndexOf = [&](AllocaInst *Slot) -> std::optional<unsigned> {
    auto It = find(Slots, Slot);
    if (It != Slots.end())
      return unsigned(It - Slots.begin());
    if (Slots.size() >= MaxSlots)
      return std::nullopt;
    Slots.push_back(Slot);
    return unsigned(Slots.size() - 1);
  };
  auto HoldsAcrossCalls = [](StoreInst *SI, AllocaInst *Slot) {
    return Slot && !hasUnknownStores(Slot) &&
           (SI->isVolatile() || isInMemory(Slot));
  };
  constexpr uint64_t SlotBits = (uint64_t(1) << MaxSlots) - 1;
  // What an instruction does to a bit: sets it, clears it, or copies another
  // bit to it
  enum class Kind { Put, Take, Copy };
  struct Effect {
    Kind K;
    unsigned Bit;
    unsigned From = 0;
  };
  DenseMap<const Instruction *, Effect> Effects;
  DenseMap<const Instruction *, uint64_t> CallTakes;
  for (User *U : A->users()) {
    auto *SI = dyn_cast<StoreInst>(U);
    if (!SI || SI->getValueOperand() != A)
      continue;
    AllocaInst *Slot = resolveSlot(SI->getPointerOperand());
    if (!HoldsAcrossCalls(SI, Slot))
      continue;
    if (auto Index = IndexOf(Slot))
      Effects[SI] = {Kind::Put, *Index};
  }
  // Loaded from a slot, or from a field or an element of one (a struct or an
  // array on the stack), which a store to any part of the slot takes
  uint64_t Initial = 0;
  std::optional<unsigned> LoadedPart;
  if (auto *LI = dyn_cast<LoadInst>(A))
    if (auto *Slot = dyn_cast<AllocaInst>(stripGEPs(LI->getPointerOperand()));
        Slot && isInMemory(Slot))
      if (auto Index = IndexOf(Slot)) {
        Initial = uint64_t(1) << *Index;
        if (LI->getPointerOperand() != Slot)
          LoadedPart = *Index;
      }
  // Copies from the slots found so far, which may find more slots
  unsigned Copies = 0;
  for (unsigned I = 0; I < Slots.size(); ++I)
    for (User *U : Slots[I]->users()) {
      auto *LI = dyn_cast<LoadInst>(U);
      // Beyond the limit, copies are not followed: their stores are taken as
      // putting another value (below), as long as the destination is tracked
      if (!LI || LI->getPointerOperand() != Slots[I] || Copies >= MaxCopies)
        continue;
      unsigned LoadBit = MaxSlots + Copies;
      bool Copied = false;
      for (User *LU : LI->users()) {
        auto *SI = dyn_cast<StoreInst>(LU);
        if (!SI || SI->getValueOperand() != LI || Effects.count(SI))
          continue;
        AllocaInst *Slot = resolveSlot(SI->getPointerOperand());
        if (!HoldsAcrossCalls(SI, Slot))
          continue;
        if (auto Index = IndexOf(Slot)) {
          Effects[SI] = {Kind::Copy, *Index, LoadBit};
          Copied = true;
        }
      }
      if (Copied) {
        ++Copies;
        Effects[LI] = {Kind::Copy, LoadBit, I};
      }
    }
  if (Slots.empty())
    return Result;
  for (unsigned I = 0; I < Slots.size(); ++I) {
    for (StoreInst *SI : storesTo(Slots[I])) {
      Value *W = SI->getValueOperand();
      if (Effects.count(SI) || Aliases.contains(W) || mergesWith(W, Aliases))
        continue;
      Effects[SI] = {Kind::Take, I};
    }
    for (User *U : Slots[I]->users())
      if (auto *II = dyn_cast<IntrinsicInst>(U);
          II && II->getIntrinsicID() == Intrinsic::lifetime_end)
        Effects[II] = {Kind::Take, I};
    for (CallBase *CB : callsWritingTo(Slots[I]))
      CallTakes[CB] |= uint64_t(1) << I;
  }
  // For a value loaded from a part of a slot, a store to any part takes it
  if (LoadedPart)
    for (Instruction *Addr : collectSlotUses(Slots[*LoadedPart]).Addresses)
      for (User *U : Addr->users())
        if (auto *SI = dyn_cast<StoreInst>(U);
            SI && SI->getPointerOperand() == Addr && !Effects.count(SI) &&
            !Aliases.contains(SI->getValueOperand()))
          Effects[SI] = {Kind::Take, *LoadedPart};

  auto *Def = dyn_cast<Instruction>(A);
  SmallVector<std::pair<const BasicBlock *, uint64_t>, 32> Worklist;
  DenseSet<std::pair<const BasicBlock *, uint64_t>> Seen;
  // Scans BB from It with State
  auto Scan = [&](BasicBlock::const_iterator It, const BasicBlock *BB,
                  uint64_t State) {
    for (; It != BB->end(); ++It) {
      const Instruction *I = &*It;
      if (I == Def)
        return;
      if (isa<CallBase>(I)) {
        Result[I] |= (State & SlotBits) ? CallReached
                                        : CallReached | CallReachedOutOfSlots;
        // A call storing to a slot is taken to do so when it returns, as
        // rb_string_value(&v) stores after converting, which may trigger GC
        if (auto T = CallTakes.find(I); T != CallTakes.end())
          State &= ~T->second;
      }
      if (auto E = Effects.find(I); E != Effects.end()) {
        const Effect &Eff = E->second;
        uint64_t Bit = uint64_t(1) << Eff.Bit;
        bool Set = Eff.K == Kind::Put ||
                   (Eff.K == Kind::Copy && (State & (uint64_t(1) << Eff.From)));
        State = Set ? (State | Bit) : (State & ~Bit);
      }
    }
    for (const BasicBlock *Succ : successors(BB))
      if (Seen.insert({Succ, State}).second)
        Worklist.push_back({Succ, State});
  };
  const Function *F = Def ? Def->getFunction() : cast<Argument>(A)->getParent();
  const BasicBlock *StartBB = Def ? Def->getParent() : &F->getEntryBlock();
  Scan(Def ? std::next(Def->getIterator()) : StartBB->begin(), StartBB,
       Initial);
  while (!Worklist.empty()) {
    auto [BB, State] = Worklist.pop_back_val();
    Scan(BB->begin(), BB, State);
  }
  return Result;
}

// The results of scanSlots, for each value A among the aliases of V
// collected for Base (V and Base decide the aliases: a value may be an alias
// of two arguments of a call, with different aliases)
class SlotScanCache {
public:
  bool isInSlotAt(Value *A, const Value *V,
                  const SmallPtrSet<Value *, 8> &Aliases,
                  const Instruction &Base, const Instruction *C) {
    auto Key = std::make_tuple(static_cast<const Value *>(A), V, &Base);
    auto It = Cache.find(Key);
    if (It == Cache.end())
      It = Cache.try_emplace(Key, scanSlots(A, Aliases)).first;
    uint8_t Flags = It->second.lookup(C);
    return (Flags & CallReached) && !(Flags & CallReachedOutOfSlots);
  }

private:
  DenseMap<std::tuple<const Value *, const Value *, const Instruction *>,
           SlotScan>
      Cache;
};

// Whether v is in a stack slot at C. A phi is when all of its incoming values
// are (whichever path it comes from, that path's value is in the slot), except
// for constants, which are not objects in the heap.
bool isResidentAt(Value *A, const Value *V,
                  const SmallPtrSet<Value *, 8> &Aliases,
                  const Instruction &Base, Instruction *C,
                  SlotScanCache &Slots, unsigned Depth = 0) {
  if (Slots.isInSlotAt(A, V, Aliases, Base, C))
    return true;
  auto *PN = dyn_cast<PHINode>(A);
  if (!PN || Depth >= 4)
    return false;
  return all_of(PN->incoming_values(), [&](Value *In) {
    return In == PN || isa<Constant>(In) ||
           isResidentAt(In, V, Aliases, Base, C, Slots, Depth + 1);
  });
}

// Tells whether a value, observed at an instruction, may come from the value v
// had at C. The values followed are v and those computed from it (the
// pointers derived from it, or the values with the same bits). In a loop, they
// may be computed again for the next iteration, but a phi may carry a value of
// the previous iteration past that (prev = p, prev = cur, or a phi of itself).
class CarriedValues {
public:
  CarriedValues(Value *V, Instruction *C,
                std::function<bool(const Value *)> IsFollowed,
                const Reachability &R)
      : V(V), C(C), IsFollowed(std::move(IsFollowed)), R(R) {}

  // Whether the pointer that the access U goes through (the pointer operand
  // of a load or a store, or an argument of a call) may be derived from v at
  // C. A pointer stored as the value is not accessed through.
  bool isAccessToValueAtC(Instruction *U) {
    if (U == C)
      return true;
    auto Carried = [&](Value *P) { return isFollowed(P) && isCarried(P, U); };
    if (auto *LI = dyn_cast<LoadInst>(U))
      return Carried(LI->getPointerOperand());
    if (auto *SI = dyn_cast<StoreInst>(U))
      return Carried(SI->getPointerOperand());
    if (auto *CB = dyn_cast<CallBase>(U))
      return any_of(CB->args(), [&](Use &Arg) { return Carried(Arg.get()); });
    return false;
  }

  // Whether X at To may be (derived from) v at C
  bool isCarried(Value *X, const Instruction *To) {
    if (!isFollowed(X))
      return false;
    auto *I = dyn_cast<Instruction>(X);
    if (!I)
      return R.reachesAfter(C, To);
    auto Key = std::make_pair(static_cast<const Value *>(X), To);
    if (auto It = Memo.find(Key); It != Memo.end())
      return It->second;
    // Around a cycle of values (q = q + 1 in a loop), assume not carried. A
    // result depending on this assumption for a query further up is not
    // cached, as it may be wrong once that query is answered.
    if (auto It = InProgress.find(Key); It != InProgress.end()) {
      MinAssumedDepth = std::min(MinAssumedDepth, It->second);
      return false;
    }
    unsigned Depth = InProgress.size();
    InProgress[Key] = Depth;
    unsigned OuterMinAssumedDepth = MinAssumedDepth;
    MinAssumedDepth = UINT_MAX;
    bool Result = computeIsCarried(I, To);
    InProgress.erase(Key);
    if (Result || MinAssumedDepth >= Depth)
      Memo[Key] = Result;
    MinAssumedDepth = std::min(OuterMinAssumedDepth, MinAssumedDepth);
    return Result;
  }

private:
  bool isFollowed(const Value *X) const { return X == V || IsFollowed(X); }

  bool computeIsCarried(Instruction *X, const Instruction *To) {
    // Not computed again after C: the value at C (for v itself, the value at C
    // by definition; for others, computed from v)
    if (R.reachesAfterWithSameValue(X, C, To))
      return true;
    // Computed again: from what the operands are at that point
    if (!R.reaches(X, To))
      return false;
    if (auto *PN = dyn_cast<PHINode>(X)) {
      for (unsigned I = 0; I < PN->getNumIncomingValues(); ++I) {
        const Instruction *Term = PN->getIncomingBlock(I)->getTerminator();
        if (R.reachesAfter(C, Term) && isCarried(PN->getIncomingValue(I), Term))
          return true;
      }
      return false;
    }
    // v itself computed again is a new value
    if (X == V)
      return false;
    return R.reachesAfter(C, X) &&
           any_of(X->operands(), [&](Value *Q) { return isCarried(Q, X); });
  }

  Value *V;
  Instruction *C;
  std::function<bool(const Value *)> IsFollowed;
  const Reachability &R;
  DenseMap<std::pair<const Value *, const Instruction *>, bool> Memo;
  // The queries being computed, with their depths, and the least depth of
  // those assumed not carried in the current computation
  DenseMap<std::pair<const Value *, const Instruction *>, unsigned> InProgress;
  unsigned MinAssumedDepth = UINT_MAX;
};

// Whether there is an actual use of H, a slot or a pointer to it, reachable
// from C. Unlike for values with the same bits as v, it does not matter
// whether H is computed again (in a loop), as it is the address of the same
// slot. A use at C itself counts when IncludeC is set, as for
// hasUseOfValueAtC.
bool hasHolderUseAfter(Value *H, Instruction *C, const Reachability &R,
                       bool IncludeC) {
  for (User *U : H->users()) {
    auto *I = dyn_cast<Instruction>(U);
    if (!I || I->isLifetimeStartOrEnd())
      continue;
    if ((IncludeC && I == C) || R.reachesAfter(C, I))
      return true;
  }
  return false;
}

// Whether X, a value with the same bits as v, is used after C while it may
// still be v at C (a use in the next iteration may be of v computed again, or
// of v carried by a phi). A use by a phi happens at the end of the incoming
// block. A use at C itself counts when IncludeC is set: the callee receives v
// and is expected to keep it, as rb_str_resize(str, ...) does.
bool hasUseOfValueAtC(Value *X, Instruction *C, CarriedValues &Carried,
                      bool IncludeC) {
  for (Use &U : X->uses()) {
    auto *I = dyn_cast<Instruction>(U.getUser());
    if (!I || I->isLifetimeStartOrEnd())
      continue;
    if (IncludeC && I == C)
      return true;
    const Instruction *At = I;
    if (auto *PN = dyn_cast<PHINode>(I))
      At = PN->getIncomingBlock(U)->getTerminator();
    if (Carried.isCarried(X, At))
      return true;
  }
  return false;
}

class CallerAnalysis;

// Whether v is live at C. It is considered live if any of the following holds:
//   - a value equal to v is used after C
//   - v is stored to a slot (by a volatile store or a store to a slot whose
//     address has escaped) and stays there until C
//   - v is loaded from a slot whose address has escaped and stays there until C
//   - a use of a slot holding v (or of a value pointing to it) follows C, and
//     the slot is not overwritten before that
//   - a value equal to v is kept alive outside this frame during the whole
//     call of the function (see CallerAnalysis)
bool isLiveAt(Value *V, Instruction *C, const DominatorTree &DT,
              const Instruction &Base, const Reachability &R,
              CallerAnalysis &CA, bool IncludeC = true);

// Tells whether a value in a function is kept alive by its callers during the
// whole call, so that the function does not have to keep it:
//   - The receiver and the arguments of a method defined with
//     rb_define_method and friends are on the VM stack during the call. With
//     argc == -1, so are the values in argv.
//   - An argument of a function with local linkage, all of whose callers are
//     in this module, when every caller keeps the passed value alive across
//     the call (it is live after the call in the caller).
// A function with external linkage, or whose address is used otherwise (as a
// callback, stored in a table, ...), may have unknown callers.
class CallerAnalysis {
public:
  CallerAnalysis(FunctionAnalysisManager &FAM, const GCFiles &Files)
      : FAM(FAM), GC(Files) {}

  bool isKeptAlive(Value *V, unsigned Depth = 0) {
    if (auto *A = dyn_cast<Argument>(V))
      return isArgumentKeptAlive(A);
    if (auto *CB = dyn_cast<CallBase>(V))
      return isReturnedFromKept(*CB, Depth);
    return isLoadedFromMethodArgv(V);
  }

  SlotScanCache &slotScans() { return SlotScans; }

  // Whether V may be a new object referred to from nowhere else, as made by a
  // conversion (#to_str, #to_io, ...) or a method (#inspect), rather than an
  // object referred to by another one (an instance variable, an element, a
  // field, ...). For an argument, a caller in the module passes such a value
  // and does not keep it across the call: that call is returned. A function
  // with no such caller in the module (or with callers elsewhere only) does
  // not count. Returns std::nullopt when V is not such a value, and nullptr
  // when it is made in this function.
  std::optional<CallBase *> freshSource(Value *V) {
    DenseMap<Value *, unsigned> Visited;
    return freshSource(V, Visited, 0);
  }

  // Whether V (a new object), or one of its Aliases, is written to where the
  // GC finds it on every path from V to C: a global variable, memory the
  // caller gives (through a pointer argument), or an object not new, by
  // RB_OBJ_WRITE (a store, with rb_gc_writebarrier after it) or a function
  // setting it (rb_ivar_set, rb_ary_push, ...). An object not new is one
  // freshSource does not take as new. A later write over it is not looked
  // for. C writing it does not count, as it may trigger GC before. Without
  // ArgumentsKept, memory an argument points to does not count: in a function
  // followed from its caller, it may be the caller's stack.
  bool isWrittenToKeptBefore(Value *V, const SmallPtrSetImpl<Value *> &Aliases,
                             Instruction *C, const Reachability &R,
                             bool ArgumentsKept = true) {
    // freshSource, judging the owners, does not look for writes in turn (see
    // isWrittenBeforeLeaving)
    SaveAndRestore InCheck(CheckingWrites, true);
    auto IsKeptOwner = [&](Value *O) { return !freshSource(O); };
    // rb_gc_writebarrier(owner, A) after the store SI, which RB_OBJ_WRITE
    // calls after storing A into owner (only when A is not a special
    // constant, so that it does not post-dominate the store). The address
    // is not checked to be in the owner, as it is often read from it
    // (DATA_PTR(owner)), but a store to the stack, on any path (the address
    // chosen by a phi or a select), does not count.
    DominatorTree &DT = FAM.getResult<DominatorTreeAnalysis>(*C->getFunction());
    auto HasWriteBarrierAfter = [&](StoreInst *SI) {
      SmallVector<const Value *, 4> Objects;
      getUnderlyingObjects(SI->getPointerOperand(), Objects);
      if (any_of(Objects, [](const Value *O) { return isa<AllocaInst>(O); }))
        return false;
      for (Value *A : Aliases)
        for (User *U : A->users()) {
          auto *CB = dyn_cast<CallBase>(U);
          const Function *F = CB ? CB->getCalledFunction() : nullptr;
          if (F && F->getName() == "rb_gc_writebarrier" &&
              CB->arg_size() == 2 && CB->getArgOperand(1) == A &&
              DT.dominates(SI, CB) && IsKeptOwner(CB->getArgOperand(0)))
            return true;
        }
      return false;
    };
    SmallPtrSet<const Instruction *, 4> Writes;
    for (Value *A : Aliases)
      for (User *U : A->users()) {
        if (auto *SI = dyn_cast<StoreInst>(U)) {
          if (SI->getValueOperand() == A &&
              (pointsToCallerMemory(SI->getPointerOperand(), ArgumentsKept) ||
               HasWriteBarrierAfter(SI)))
            Writes.insert(SI);
        } else if (auto *CB = dyn_cast<CallBase>(U)) {
          // As the owner, it is new itself
          auto Owner = ownerWrittenBy(*CB);
          if (Owner && (*Owner < 0 || (CB->arg_size() > unsigned(*Owner) &&
                                       IsKeptOwner(CB->getArgOperand(*Owner)))))
            Writes.insert(CB);
          for (Use &Arg : CB->args())
            if (Arg.get() == A &&
                writesArgumentToKept(*CB, CB->getArgOperandNo(&Arg)))
              Writes.insert(CB);
        }
      }
    if (Writes.empty())
      return false;
    // From the definition, or the start of the function for an argument
    const Instruction *From = dyn_cast<Instruction>(V);
    if (!From) {
      From = &C->getFunction()->getEntryBlock().front();
      if (Writes.contains(From))
        return true;
    }
    return !R.reachesAvoiding(From, C, Writes);
  }

  // Whether the function CB calls, defined here, writes its argument ArgNo
  // to where the GC finds it on every path to its return (as
  // pinned_list_store, by RB_OBJ_WRITE), memory its arguments point to not
  // counting, as it may be the stack of the caller. The owners are judged as
  // what CB passes, the call being followed (see freshReturnedBy). A call
  // back to a function being looked at is not taken to write. The result is
  // kept for the calls looked at with no call being followed, as it depends
  // on them.
  bool writesArgumentToKept(CallBase &CB, unsigned ArgNo) {
    Function *F = CB.getCalledFunction();
    if (!F || !hasKnownBody(*F) || ArgNo >= F->arg_size())
      return false;
    bool Outermost = Followed.empty();
    if (Outermost)
      if (auto It = WritesArgument.find({&CB, ArgNo}); It != WritesArgument.end())
        return It->second;
    if (!WritingArgument.insert({F, ArgNo}).second)
      return false;
    SaveAndRestore OuterExceeded(DepthExceeded, false);
    Followed.push_back(&CB);
    Argument *A = F->getArg(ArgNo);
    SmallPtrSet<Value *, 1> Aliases{A};
    const Reachability &R = reachabilityOf(*F);
    bool Result = false;
    for (BasicBlock &BB : *F)
      if (auto *RI = dyn_cast<ReturnInst>(BB.getTerminator())) {
        Result = isWrittenToKeptBefore(A, Aliases, RI, R, false);
        if (!Result)
          break;
      }
    Followed.pop_back();
    WritingArgument.erase({F, ArgNo});
    if (Outermost)
      WritesArgument[{&CB, ArgNo}] = Result;
    return Result;
  }

  const Reachability &reachabilityOf(Function &F) {
    auto &Slot = Reach[&F];
    if (!Slot)
      Slot = std::make_unique<Reachability>(F);
    return *Slot;
  }

private:
  struct FunctionUses {
    // Whether all the uses are known: direct calls and method definitions
    bool Known = false;
    SmallVector<CallBase *, 4> Calls;
    // The kinds of argc in the method definitions. With argc >= 0, the
    // receiver and the arguments are on the VM stack; with -1, the receiver
    // (the third argument) and argv; with -2, only the receiver (the first
    // argument), as the arguments are in an Array made for the call.
    bool DefinedWithFixedArgc = false;
    bool DefinedWithArgcM1 = false;
    bool DefinedWithArgcM2 = false;
    bool DefinedWithUnknownArgc = false;

    bool definedAsMethod() const {
      return DefinedWithFixedArgc || DefinedWithArgcM1 || DefinedWithArgcM2 ||
             DefinedWithUnknownArgc;
    }

    // Whether the argument is on the VM stack in every method definition
    bool isArgumentOnVMStack(unsigned ArgNo) const {
      return !DefinedWithUnknownArgc && (!DefinedWithArgcM1 || ArgNo == 2) &&
             (!DefinedWithArgcM2 || ArgNo == 0);
    }

    // Whether argv is on the VM stack in every method definition
    bool isArgvOnVMStack() const {
      return DefinedWithArgcM1 && !DefinedWithFixedArgc && !DefinedWithArgcM2 &&
             !DefinedWithUnknownArgc;
    }
  };

  // For a function defining a method, the indices of the function pointer and
  // argc arguments
  static std::optional<std::pair<unsigned, unsigned>>
  methodDefinitionArgs(StringRef Name) {
    static const StringSet<> WithClass = {
        "rb_define_method",           "rb_define_method_id",
        "rb_define_private_method",   "rb_define_protected_method",
        "rb_define_singleton_method", "rb_define_module_function",
    };
    if (WithClass.contains(Name))
      return std::make_pair(2u, 3u);
    if (Name == "rb_define_global_function")
      return std::make_pair(1u, 2u);
    return std::nullopt;
  }

  const FunctionUses &usesOf(Function *F) {
    auto [It, Inserted] = Uses.try_emplace(F);
    FunctionUses &FU = It->second;
    if (!Inserted)
      return FU;
    if (!F->hasLocalLinkage())
      return FU;
    FU.Known = true;
    for (Use &U : F->uses()) {
      auto *CB = dyn_cast<CallBase>(U.getUser());
      if (CB && CB->isCallee(&U)) {
        FU.Calls.push_back(CB);
        continue;
      }
      const Function *Callee = CB ? CB->getCalledFunction() : nullptr;
      auto Def = Callee ? methodDefinitionArgs(Callee->getName()) : std::nullopt;
      if (!Def || U.getOperandNo() != Def->first ||
          CB->arg_size() <= Def->second) {
        FU.Known = false;
        break;
      }
      auto *Argc = dyn_cast<ConstantInt>(CB->getArgOperand(Def->second));
      int64_t N = Argc ? Argc->getSExtValue() : -3;
      if (N >= 0)
        FU.DefinedWithFixedArgc = true;
      else if (N == -1)
        FU.DefinedWithArgcM1 = true;
      else if (N == -2)
        FU.DefinedWithArgcM2 = true;
      else
        FU.DefinedWithUnknownArgc = true;
    }
    return FU;
  }

  // An argument passed around a cycle of calls is assumed not kept when it is
  // reached again, which only makes more reports. A result that depends on
  // this assumption for an argument further up is not cached, so that the
  // result for each argument does not depend on the order of queries. A true
  // result is cached anyway, since it holds without the assumption.
  bool isArgumentKeptAlive(Argument *A) {
    if (auto It = ArgCache.find(A); It != ArgCache.end())
      return It->second;
    if (auto It = InProgress.find(A); It != InProgress.end()) {
      MinAssumedDepth = std::min(MinAssumedDepth, It->second);
      return false;
    }
    unsigned Depth = InProgress.size();
    InProgress[A] = Depth;
    unsigned OuterMinAssumedDepth = MinAssumedDepth;
    MinAssumedDepth = UINT_MAX;
    // A copy: the checks of the calls look up the uses of other functions,
    // which may grow the table and move what a reference would point to
    const FunctionUses FU = usesOf(A->getParent());
    bool Kept = FU.Known &&
                (!FU.definedAsMethod() ||
                 FU.isArgumentOnVMStack(A->getArgNo())) &&
                all_of(FU.Calls, [&](CallBase *CB) {
      return CB->arg_size() > A->getArgNo() &&
             isKeptAcrossCall(CB->getArgOperand(A->getArgNo()), CB);
    });
    InProgress.erase(A);
    if (Kept || MinAssumedDepth >= Depth)
      ArgCache[A] = Kept;
    MinAssumedDepth = std::min(OuterMinAssumedDepth, MinAssumedDepth);
    return Kept;
  }

  // The functions returning an object referred to from elsewhere (an instance
  // variable, an element, a constant, the name of a symbol, ...)
  static bool returnsExistingObject(const Function *F) {
    static const StringSet<> Names = {
        "rb_ivar_get", "rb_attr_get", "rb_iv_get", "rb_ivar_lookup",
        "rb_hash_aref", "rb_hash_lookup", "rb_hash_lookup2", "rb_hash_fetch",
        "rb_ary_entry", "rb_ary_last", "rb_ary_shift", "rb_ary_pop",
        "rb_ary_delete_at", "rb_struct_aref", "rb_struct_getmember",
        "rb_const_get", "rb_const_get_at", "rb_const_get_from",
        "rb_path2class", "rb_gv_get", "rb_gvar_get", "rb_sym2str",
        "rb_id2str", "rb_id2sym", "rb_to_symbol", "rb_obj_class",
        "rb_class_real", "rb_class_of", "rb_singleton_class",
        "rb_class_superclass", "rb_mod_name", "rb_iseq_path",
        "rb_thread_current", "rb_thread_main", "rb_errinfo",
        "rb_backref_get", "rb_lastline_get", "rb_current_receiver",
        "rb_ractor_stdin", "rb_ractor_stdout", "rb_ractor_stderr"};
    return F && Names.contains(F->getName());
  }

  // The positions of the arguments of rb_scan_args and rb_scan_args_kw
  struct ScanArgsPositions {
    unsigned Argv;
    unsigned Format;
  };

  static std::optional<ScanArgsPositions> scanArgsPositions(const CallBase &CB) {
    static const StringMap<ScanArgsPositions> Positions = {
        {"rb_scan_args", {1, 2}},
        {"rb_scan_args_kw", {2, 3}},
    };
    const Function *Callee = CB.getCalledFunction();
    if (!Callee)
      return std::nullopt;
    auto It = Positions.find(Callee->getName());
    if (It == Positions.end())
      return std::nullopt;
    return It->second;
  }

  // Whether the call writes through the pointers it receives only elements
  // of its argv or nil: rb_scan_args with a format of numbers only (with "*",
  // ":" or "&", it writes a new Array, Hash or Proc)
  static bool copiesFromArgvOnly(const CallBase &CB) {
    auto Pos = scanArgsPositions(CB);
    StringRef Format;
    return Pos && CB.arg_size() > Pos->Format &&
           getConstantStringInfo(CB.getArgOperand(Pos->Format), Format) &&
           all_of(Format, [](char C) { return isDigit(C); });
  }

  // Whether the call writes through the pointers it receives only a value
  // found in a table (st_lookup, rb_id_table_lookup, ...), an object referred
  // to from there
  static bool writesTableValueOnly(const CallBase &CB) {
    static const StringSet<> Names = {"rb_st_lookup", "rb_st_get_key",
                                      "rb_id_table_lookup",
                                      "rb_hash_stlike_lookup"};
    const Function *Callee = CB.getCalledFunction();
    return Callee && Names.contains(Callee->getName());
  }

  // The argument of a function writing the others into it, or -1 for one
  // registering its argument as marked forever, or std::nullopt
  static std::optional<int> ownerWrittenBy(const CallBase &CB) {
    static const StringMap<int> Owners = {
        {"rb_ivar_set", 0},     {"rb_iv_set", 0},
        {"rb_hash_aset", 0},    {"rb_ary_push", 0},
        {"rb_ary_store", 0},    {"rb_const_set", 0},
        {"rb_gc_register_mark_object", -1},
        {"rb_vm_register_global_object", -1}};
    const Function *Callee = CB.getCalledFunction();
    if (!Callee)
      return std::nullopt;
    auto It = Owners.find(Callee->getName());
    if (It == Owners.end())
      return std::nullopt;
    return It->second;
  }

  // Whether P points into a global variable, or memory the caller gives,
  // whatever path it takes
  static bool pointsToCallerMemory(Value *P, bool ArgumentsKept) {
    SmallVector<const Value *, 4> Objects;
    getUnderlyingObjects(P, Objects);
    return all_of(Objects, [&](const Value *O) {
      return isa<GlobalVariable>(O) || (ArgumentsKept && isa<Argument>(O));
    });
  }

  // What a load of the VALUE at the start of a slot may read: the values
  // stored, and the elements of the arrays rb_scan_args copies from
  struct SlotContents {
    SmallVector<Value *, 4> Stored;
    SmallVector<Value *, 2> CopiedFromArrays;
  };

  // std::nullopt when a call (rb_string_value(&s), which may convert by
  // #to_str), a store of part of it, or a store not known may put a new
  // object there
  std::optional<SlotContents> slotContents(AllocaInst *Slot) {
    if (hasUnknownStores(Slot))
      return std::nullopt;
    SlotContents Contents;
    for (CallBase *CB : callsWritingTo(Slot)) {
      if (writesTableValueOnly(*CB))
        continue;
      if (!copiesFromArgvOnly(*CB))
        return std::nullopt;
      Contents.CopiedFromArrays.push_back(
          CB->getArgOperand(scanArgsPositions(*CB)->Argv));
    }
    for (auto &[SI, Exact] : collectSlotUses(Slot).Stores) {
      if (!Exact)
        return std::nullopt;
      Contents.Stored.push_back(SI->getValueOperand());
    }
    return Contents;
  }

  // Where the VALUE read through Ptr, with Offset more (unknown as
  // std::nullopt), comes from: in a variable on the stack, at its start,
  // what is stored there; elsewhere in it (an element of an array, a field
  // of a struct), possibly a new object, as its stores are not tracked; in
  // other memory (argv), an object referred to from there. An address chosen
  // by a phi or a select is followed by each of the addresses, at the offset
  // from it; around a loop, the offset is not known, so through an address
  // that may be of one of several objects, one of them a variable, possibly
  // a new object.
  std::optional<CallBase *> freshFromMemory(Value *Ptr,
                                            std::optional<int64_t> Offset,
                                            const DataLayout &DL,
                                            DenseMap<Value *, unsigned> &Visited,
                                            unsigned Depth) {
    SmallVector<const Value *, 4> Objects;
    getUnderlyingObjects(Ptr, Objects, /*LI=*/nullptr, /*MaxLookup=*/0);
    if (Objects.size() > 1) {
      APInt Delta(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
      Value *Base = Ptr->stripAndAccumulateConstantOffsets(DL, Delta, true);
      SmallVector<Value *, 4> Addresses;
      if (auto *PN = dyn_cast<PHINode>(Base))
        Addresses.append(PN->incoming_values().begin(),
                         PN->incoming_values().end());
      else if (auto *SI = dyn_cast<SelectInst>(Base))
        Addresses.append({SI->getTrueValue(), SI->getFalseValue()});
      if (!Addresses.empty() && SplitAddresses.insert(Base).second) {
        std::optional<int64_t> BaseOffset;
        if (Offset)
          BaseOffset = *Offset + Delta.getSExtValue();
        std::optional<CallBase *> R;
        for (Value *Address : Addresses)
          if ((R = freshFromMemory(Address, BaseOffset, DL, Visited, Depth)))
            break;
        SplitAddresses.erase(Base);
        return R;
      }
    }
    // Through an argument of a function whose body is followed, what the
    // call passes points to (at an offset known only when it is the only
    // object). What the function writes there is seen from the caller: in a
    // variable, by the call taking its address (see slotContents); elsewhere,
    // an object referred to from there. A variable on the stack among the
    // objects may hold a new object.
    if (any_of(Objects, [&](const Value *O) { return followedCallOf(O); })) {
      for (const Value *O : Objects) {
        if (isa<AllocaInst>(O))
          return nullptr;
        auto *A = const_cast<Argument *>(dyn_cast<Argument>(O));
        if (!A || !followedCallOf(A))
          continue;
        APInt Delta(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
        std::optional<int64_t> ArgOffset;
        if (Objects.size() == 1 && Offset &&
            Ptr->stripAndAccumulateConstantOffsets(DL, Delta, true) == A)
          ArgOffset = Delta.getSExtValue() + *Offset;
        if (auto R = inCallerOf(A, [&](Value *Passed,
                                       DenseMap<Value *, unsigned> &V) {
              return freshFromMemory(Passed, ArgOffset, DL, V, Depth + 1);
            }))
          return R;
      }
      return std::nullopt;
    }
    if (none_of(Objects, [](const Value *O) { return isa<AllocaInst>(O); }))
      return std::nullopt;
    if (Objects.size() != 1)
      return nullptr;
    auto *Slot = const_cast<AllocaInst *>(cast<AllocaInst>(Objects.front()));
    APInt Delta(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
    if (Ptr->stripAndAccumulateConstantOffsets(DL, Delta, true) != Slot ||
        !Offset || Delta.getSExtValue() + *Offset != 0)
      return nullptr;
    auto Contents = slotContents(Slot);
    if (!Contents)
      return nullptr;
    for (Value *Stored : Contents->Stored)
      if (auto R = freshSource(Stored, Visited, Depth))
        return R;
    // Any element of the array may be copied
    for (Value *Array : Contents->CopiedFromArrays)
      if (auto R = freshFromMemory(Array, std::nullopt, DL, Visited, Depth + 1))
        return R;
    return std::nullopt;
  }

  // Visited has the least depth each value was followed at, so that a value
  // reached again by a shorter path, beyond the limit before, is followed
  // again, and the result does not depend on the order of the paths
  std::optional<CallBase *> freshSource(Value *V,
                                        DenseMap<Value *, unsigned> &Visited,
                                        unsigned Depth) {
    if (isa<Constant>(V))
      return std::nullopt;
    if (Depth > 4) {
      DepthExceeded = true;
      return std::nullopt;
    }
    if (auto [It, New] = Visited.try_emplace(V, Depth); !New) {
      if (It->second <= Depth)
        return std::nullopt;
      It->second = Depth;
    }
    if (auto *A = dyn_cast<Argument>(V)) {
      // Of a function whose body is followed, what the call passes
      if (followedCallOf(A))
        return inCallerOf(A, [&](Value *Passed, DenseMap<Value *, unsigned> &V) {
          return freshSource(Passed, V, Depth + 1);
        });
      for (Use &U : A->getParent()->uses()) {
        auto *CB = dyn_cast<CallBase>(U.getUser());
        if (!CB || !CB->isCallee(&U) || CB->arg_size() <= A->getArgNo())
          continue;
        Value *Passed = CB->getArgOperand(A->getArgNo());
        if (freshSource(Passed, Visited, Depth + 1) &&
            !isKeptAcrossCall(Passed, CB))
          return CB;
      }
      return std::nullopt;
    }
    if (auto *CB = dyn_cast<CallBase>(V)) {
      if (returnsFirstArgument(*CB) && CB->arg_size() > 0)
        return freshSource(CB->getArgOperand(0), Visited, Depth);
      Function *F = CB->getCalledFunction();
      if (returnsExistingObject(F))
        return std::nullopt;
      if (!F || !hasKnownBody(*F))
        return nullptr;
      // A function defined here returning one of its arguments, or what one
      // points to (see freshFromMemory)
      if (auto Src = returnedSource(*F); Src && CB->arg_size() > Src->ArgNo) {
        Value *Arg = CB->getArgOperand(Src->ArgNo);
        if (!Src->ThroughPointer)
          return freshSource(Arg, Visited, Depth);
        return freshFromMemory(Arg, Src->Offset, CB->getDataLayout(),
                               Visited, Depth);
      }
      if (makesObjectsElsewhere(*F))
        return nullptr;
      return freshReturnedBy(*CB, *F, Visited, Depth);
    }
    SmallVector<Value *, 4> Sources;
    if (auto *PN = dyn_cast<PHINode>(V)) {
      for (unsigned I = 0; I < PN->getNumIncomingValues(); ++I)
        if (!isWrittenBeforeLeaving(PN->getIncomingValue(I),
                                    PN->getIncomingBlock(I)->getTerminator()))
          Sources.push_back(PN->getIncomingValue(I));
    } else if (auto *SI = dyn_cast<SelectInst>(V))
      Sources.append({SI->getTrueValue(), SI->getFalseValue()});
    else if (auto *CI = dyn_cast<CastInst>(V))
      Sources.push_back(CI->getOperand(0));
    else if (auto *LI = dyn_cast<LoadInst>(V))
      return freshFromMemory(LI->getPointerOperand(), 0, LI->getDataLayout(),
                             Visited, Depth);
    for (Value *Src : Sources)
      if (auto R = freshSource(Src, Visited, Depth))
        return R;
    return std::nullopt;
  }

  // Whether what F returns may be a new object read from memory not
  // followed: of the GC (an object allocated from a free list), or the
  // stack of the VM running Ruby code (vm_exec, named rb_vm_exec by a macro,
  // and its loop vm_exec_core)
  bool makesObjectsElsewhere(const Function &F) const {
    static const StringSet<> VMNames = {"rb_vm_exec", "vm_exec_core"};
    StringRef Name = F.getName();
    return isGCEntryFunction(Name) || GC.contains(F) ||
           VMNames.contains(Name);
  }

  // The call followed into the body of the function the argument O belongs
  // to, the innermost one, or nullptr
  CallBase *followedCallOf(const Value *O) const {
    auto *A = dyn_cast<Argument>(O);
    if (!A)
      return nullptr;
    for (CallBase *CB : reverse(Followed))
      if (CB->getCalledFunction() == A->getParent())
        return CB;
    return nullptr;
  }

  // Fn applied to what the call followed into A's function passes as A, in
  // the caller, where the values are visited anew, as they are those of
  // another context. (The calls followed from inside the callee still are,
  // which changes nothing: a function is followed once at a time, so they
  // are not of the caller's arguments, and a call to one of them in the
  // caller is followed by its arguments, its other sources being followed
  // inside.) Reaching the depth limit there is as reaching it without
  // following the call, which matters only inside the body of a call
  // followed further out.
  template <typename FnT>
  std::optional<CallBase *> inCallerOf(Argument *A, FnT Fn) {
    CallBase *CB = followedCallOf(A);
    if (CB->arg_size() <= A->getArgNo())
      return nullptr;
    bool InsideOuter = Followed.front() != CB;
    bool InnerExceeded = std::exchange(DepthExceeded, false);
    DenseMap<Value *, unsigned> Visited;
    auto R = Fn(CB->getArgOperand(A->getArgNo()), Visited);
    DepthExceeded = InnerExceeded || (DepthExceeded && InsideOuter);
    return R;
  }

  // What a function defined here returns, followed in its body, its
  // arguments being what CB passes (see inCallerOf): nullptr when it may be a
  // new object made there or deeper, which it is also taken to be when the
  // depth limit is reached. A call back to a function being followed
  // (recursion) returns what that function returns, followed in the outer
  // call, but given what this call passes: only the arguments are followed.
  std::optional<CallBase *> freshReturnedBy(CallBase &CB, Function &F,
                                            DenseMap<Value *, unsigned> &Visited,
                                            unsigned Depth) {
    if (CB.arg_size() < F.arg_size())
      return nullptr;
    if (any_of(Followed,
               [&](CallBase *O) { return O->getCalledFunction() == &F; })) {
      for (Value *Arg : CB.args()) {
        auto R = Arg->getType()->isPointerTy()
                     ? freshFromMemory(Arg, std::nullopt, CB.getDataLayout(),
                                       Visited, Depth + 1)
                     : freshSource(Arg, Visited, Depth + 1);
        if (R)
          return R;
      }
      return std::nullopt;
    }
    bool OuterExceeded = std::exchange(DepthExceeded, false);
    Followed.push_back(&CB);
    DenseMap<Value *, unsigned> Inside;
    std::optional<CallBase *> Result;
    for (BasicBlock &BB : F) {
      auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
      if (RI && RI->getReturnValue() &&
          !isWrittenBeforeLeaving(RI->getReturnValue(), RI) &&
          (Result = freshSource(RI->getReturnValue(), Inside, Depth + 1)))
        break;
    }
    Followed.pop_back();
    if (!Result && DepthExceeded)
      Result = nullptr;
    DepthExceeded = OuterExceeded;
    return Result;
  }

  // Whether V is written to where the GC finds it on every path from V to
  // Exit, the return of the function or the end of a block V flows from into
  // a phi, so that it is not new when it leaves there (as a new object put in
  // a cache and registered before it is returned). Inside isWrittenToKeptBefore
  // this is not looked for, so that judging the owners does not recur: V is
  // then taken as not written.
  bool isWrittenBeforeLeaving(Value *V, Instruction *Exit) {
    if (CheckingWrites || isa<Constant>(V))
      return false;
    Function &F = *Exit->getFunction();
    bool FollowedFromCaller = any_of(
        Followed, [&](CallBase *CB) { return CB->getCalledFunction() == &F; });
    SmallPtrSet<Value *, 1> Aliases{V};
    return isWrittenToKeptBefore(V, Aliases, Exit, reachabilityOf(F),
                                 !FollowedFromCaller);
  }

  bool isKeptAcrossCall(Value *Arg, CallBase *CB) {
    // A constant (Qnil, a Fixnum, ...) is not an object made in the heap at
    // run time. (Constants also have no use lists to analyze.)
    if (isa<Constant>(Arg))
      return true;
    Function &Caller = *CB->getFunction();
    auto &DT = FAM.getResult<DominatorTreeAnalysis>(Caller);
    return isLiveAt(Arg, CB, DT, *CB, reachabilityOf(Caller), *this,
                    /*IncludeC=*/false);
  }

  // Whether V is loaded from argv of a method with argc == -1 that is called
  // only by the VM and does not write to argv
  bool isLoadedFromMethodArgv(Value *V) {
    auto *LI = dyn_cast<LoadInst>(V);
    return LI && pointsIntoMethodArgv(LI->getPointerOperand());
  }

  // Whether P points into argv of a method with argc == -1 that is called
  // only by the VM and does not write to argv
  bool pointsIntoMethodArgv(Value *P) {
    while (auto *GEP = dyn_cast<GEPOperator>(P))
      P = GEP->getPointerOperand();
    auto *Argv = dyn_cast<Argument>(P);
    if (!Argv || Argv->getArgNo() != 1 || !Argv->getType()->isPointerTy())
      return false;
    const FunctionUses &FU = usesOf(Argv->getParent());
    return FU.Known && FU.Calls.empty() && FU.isArgvOnVMStack() &&
           !isWrittenThrough(Argv);
  }

  // What a function returns, when it is always the same argument, or a value
  // read through the same argument, which it only reads (as string_options
  // in the prism extension returns argv[0])
  struct ReturnedSource {
    unsigned ArgNo;
    bool ThroughPointer;
    // Through the pointer, the offset read at, when constant
    std::optional<int64_t> Offset;

    // The same argument, returned itself or read through, at whatever offset
    bool sameSourceAs(const ReturnedSource &O) const {
      return ArgNo == O.ArgNo && ThroughPointer == O.ThroughPointer;
    }
  };

  std::optional<ReturnedSource> returnedSource(Function &F) {
    auto [It, Inserted] = Returned.try_emplace(&F);
    if (!Inserted)
      return It->second;
    std::optional<ReturnedSource> Result;
    for (BasicBlock &BB : F) {
      auto *RI = dyn_cast<ReturnInst>(BB.getTerminator());
      if (!RI)
        continue;
      Value *RV = RI->getReturnValue();
      std::optional<ReturnedSource> S;
      if (auto *A = dyn_cast_or_null<Argument>(RV)) {
        S = ReturnedSource{A->getArgNo(), false, std::nullopt};
      }
      else if (auto *LI = dyn_cast_or_null<LoadInst>(RV)) {
        const DataLayout &DL = LI->getDataLayout();
        Value *P = LI->getPointerOperand();
        // The argument read through, at a constant offset (through GEPs and
        // calls returning their argument), or else at an unknown offset
        // (through GEPs only)
        APInt Delta(DL.getIndexTypeSizeInBits(P->getType()), 0);
        std::optional<int64_t> Offset;
        Value *Base = P->stripAndAccumulateConstantOffsets(DL, Delta, true);
        if (isa<Argument>(Base)) {
          Offset = Delta.getSExtValue();
        }
        else {
          Base = P;
          while (auto *GEP = dyn_cast<GEPOperator>(Base))
            Base = GEP->getPointerOperand();
        }
        if (auto *A = dyn_cast<Argument>(Base); A && A->onlyReadsMemory())
          S = ReturnedSource{A->getArgNo(), true, Offset};
      }
      if (!S || (Result && !Result->sameSourceAs(*S)))
        return Returned[&F] = std::nullopt;
      // Read through the same argument at offsets differing by the path:
      // the offset is not known
      if (Result && S->Offset != Result->Offset)
        S->Offset = std::nullopt;
      Result = S;
    }
    return Returned[&F] = Result;
  }

  // Whether the value returned by a call of a function defined here is kept
  // alive: the argument it returns is, or the pointer it reads through
  // points into argv of a method on the VM stack
  bool isReturnedFromKept(CallBase &CB, unsigned Depth) {
    Function *F = CB.getCalledFunction();
    if (!F || !hasKnownBody(*F) || Depth >= 4)
      return false;
    auto Src = returnedSource(*F);
    if (!Src || CB.arg_size() <= Src->ArgNo)
      return false;
    Value *Arg = CB.getArgOperand(Src->ArgNo);
    if (Src->ThroughPointer)
      return pointsIntoMethodArgv(Arg);
    return isa<Constant>(Arg) || isKeptAlive(Arg, Depth + 1);
  }

  // Whether the argument is an array of VALUEs that the function was checked
  // to only read: argv of rb_scan_args and rb_scan_args_kw (unlike the
  // pointers after the format, which they write to)
  static bool onlyReadsValueArray(const CallBase &CB, unsigned ArgNo) {
    auto Pos = scanArgsPositions(CB);
    return Pos && Pos->Argv == ArgNo;
  }

  // Whether something may write through Ptr (or what is derived from it).
  // Any use not known to only read is considered to write: a call may write
  // through the pointer, and so may anything after it is stored to memory.
  static bool isWrittenThrough(Value *Ptr) {
    SmallVector<Value *, 8> Worklist{Ptr};
    SmallPtrSet<Value *, 8> Seen;
    while (!Worklist.empty()) {
      Value *P = Worklist.pop_back_val();
      if (!Seen.insert(P).second)
        continue;
      for (Use &U : P->uses()) {
        User *Usr = U.getUser();
        if (isa<LoadInst, ICmpInst>(Usr))
          continue;
        if (isa<GetElementPtrInst, PHINode, SelectInst>(Usr)) {
          Worklist.push_back(Usr);
          continue;
        }
        if (auto *CB = dyn_cast<CallBase>(Usr)) {
          if (CB->isLifetimeStartOrEnd() || isa<DbgInfoIntrinsic>(CB))
            continue;
          if (CB->isArgOperand(&U)) {
            unsigned ArgNo = CB->getArgOperandNo(&U);
            if ((CB->onlyReadsMemory(ArgNo) && CB->doesNotCapture(ArgNo)) ||
                onlyReadsValueArray(*CB, ArgNo))
              continue;
          }
        }
        return true;
      }
    }
    return false;
  }

  FunctionAnalysisManager &FAM;
  const GCFiles &GC;
  DenseMap<Function *, FunctionUses> Uses;
  DenseMap<Function *, std::optional<ReturnedSource>> Returned;
  DenseMap<Argument *, bool> ArgCache;
  // The arguments being computed, with their depths
  DenseMap<Argument *, unsigned> InProgress;
  // The least depth of the arguments assumed not kept in the computation
  unsigned MinAssumedDepth = UINT_MAX;
  DenseMap<Function *, std::unique_ptr<Reachability>> Reach;
  SlotScanCache SlotScans;
  // The calls whose callees' bodies are being followed by freshSource,
  // innermost last (see freshReturnedBy)
  SmallVector<CallBase *, 4> Followed;
  // Whether freshSource stopped at its depth limit since this was cleared
  bool DepthExceeded = false;
  // Whether isWrittenToKeptBefore is running (see isWrittenBeforeLeaving)
  bool CheckingWrites = false;
  // Whether each call's callee writes each argument to where the GC finds
  // it (see writesArgumentToKept), and the functions and arguments being
  // looked at
  DenseMap<std::pair<CallBase *, unsigned>, bool> WritesArgument;
  DenseSet<std::pair<Function *, unsigned>> WritingArgument;
  // The phis and selects of addresses being followed by each address in
  // freshFromMemory
  SmallPtrSet<Value *, 4> SplitAddresses;
};

bool isLiveAt(Value *V, Instruction *C, const DominatorTree &DT,
              const Instruction &Base, const Reachability &R,
              CallerAnalysis &CA, bool IncludeC) {
  auto Aliases = collectValueAliases(V, &DT, &Base);
  // A slot holding a value merging v with a constant (orig = c ? v : Qnil)
  // may not hold v, which is left to the confirmation on one path. The value
  // itself used at C or after is v on the paths where it is.
  auto SlotAliases =
      collectValueAliases(V, &DT, &Base, /*WithConstantMerges=*/false);
  // The aliases computed before v, and computed again before C: new values
  SmallPtrSet<Value *, 8> Stale;
  for (Value *A : collectOrigins(V, DT))
    if (!R.reachesAfterWithSameValue(A, cast<Instruction>(V), C))
      Stale.insert(A);
  CarriedValues Carried(
      V, C,
      [&](const Value *X) {
        return Aliases.contains(X) && !Stale.contains(X);
      },
      R);
  for (Value *A : Aliases) {
    if (Stale.contains(A))
      continue;
    if (hasUseOfValueAtC(A, C, Carried, IncludeC))
      return true;
    if (!SlotAliases.contains(A))
      continue;
    if (isResidentAt(A, V, SlotAliases, Base, C, CA.slotScans()))
      return true;
    for (AllocaInst *Slot : collectSlots(A)) {
      if (mayBeOverwrittenBefore(Slot, A, SlotAliases, C, R) ||
          mayBeReachedWithoutStore(Slot, V, C, R))
        continue;
      for (Value *H : collectHolders(Slot))
        if (hasHolderUseAfter(H, C, R, IncludeC))
          return true;
    }
  }
  for (Value *A : Aliases)
    if (CA.isKeptAlive(A))
      return true;
  return false;
}

// Where v comes from, used to prioritize triage (greater is higher).
//   call:     returned by a call; likely referenced only from this frame
//   argument: an argument; often reachable from the caller (e.g. a receiver)
//   loaded:   loaded from memory; often reachable from where it was loaded
enum class Origin { Other, Loaded, Argument, Call };

StringRef originName(Origin O) {
  switch (O) {
  case Origin::Call:
    return "call";
  case Origin::Argument:
    return "argument";
  case Origin::Loaded:
    return "loaded";
  case Origin::Other:
    return "other";
  }
  llvm_unreachable("unknown origin");
}

Origin originOf(Value *V, SmallPtrSetImpl<Value *> &Visited) {
  if (!Visited.insert(V).second)
    return Origin::Other;
  if (isa<Argument>(V))
    return Origin::Argument;
  if (auto *CB = dyn_cast<CallBase>(V))
    return returnsFirstArgument(*CB) ? originOf(CB->getArgOperand(0), Visited)
                                     : Origin::Call;
  SmallVector<Value *, 4> Sources;
  if (auto *PN = dyn_cast<PHINode>(V))
    Sources.append(PN->incoming_values().begin(), PN->incoming_values().end());
  else if (auto *SI = dyn_cast<SelectInst>(V))
    Sources.append({SI->getTrueValue(), SI->getFalseValue()});
  else if (auto *LI = dyn_cast<LoadInst>(V)) {
    // For a slot of an address-taken variable, follow the values stored to it
    if (!isa<AllocaInst>(LI->getPointerOperand()))
      return Origin::Loaded;
    for (User *U : LI->getPointerOperand()->users())
      if (auto *St = dyn_cast<StoreInst>(U);
          St && St->getPointerOperand() == LI->getPointerOperand())
        Sources.push_back(St->getValueOperand());
  }
  Origin Best = Origin::Other;
  for (Value *Src : Sources)
    Best = std::max(Best, originOf(Src, Visited));
  return Best;
}

Origin originOf(Value *V) {
  SmallPtrSet<Value *, 8> Visited;
  return originOf(V, Visited);
}

void printLocation(raw_ostream &OS, const Instruction &I) {
  if (const DebugLoc &DL = I.getDebugLoc())
    OS << DL->getFilename() << ":" << DL.getLine();
  else
    OS << "<unknown>";
}

// Unconfirmed when the confirmation on one path (PathConfirmation) gave up:
// such a report is more likely a false one.
void report(Function &F, Value *V, CallBase &C, Instruction &Use,
            bool Unconfirmed, CallBase *PassedBy = nullptr) {
  raw_ostream &OS = outs();
  OS << "gc-guard-check: " << F.getName() << ": pointer derived from ";
  V->printAsOperand(OS, false);
  OS << " is used at ";
  printLocation(OS, Use);
  OS << " after ";
  if (Function *Callee = C.getCalledFunction())
    OS << "call to " << Callee->getName();
  else
    OS << "indirect call";
  OS << " at ";
  printLocation(OS, C);
  OS << " without keeping it alive ";
  if (Unconfirmed)
    OS << "[unconfirmed] ";
  // In the fresh-only mode, the caller passing a new object as v
  if (PassedBy) {
    OS << "[passed by " << PassedBy->getFunction()->getName() << " at ";
    printLocation(OS, *PassedBy);
    OS << "] ";
  }
  OS << "[origin=" << originName(originOf(V)) << "]\n";
}

// Confirms a report on one path. The checks above look at the stack slots
// holding v and at the pointers used after C separately, each on some path,
// so they may be satisfied only on different paths: in pack_pack of CRuby, v
// is out of its slot at C only in a later iteration where the call receives
// "" rather than a pointer into v. This follows the paths from the definition
// of v, tracking at once the slots holding v and the values that are v or
// derived from it, and confirms the report if, on one path, C is reached
// with v in no slot and an access through a pointer derived from v follows.
// Each value is computed again on the path from what its operands are then;
// the definition of v executed again makes v a new value, while a pointer
// carried by a phi may still be derived from the previous one (prev = p).
//
// It is used only to drop reports, so it gives up (keeping the report) when
// the state does not fit in its bits or the paths are too many.
class PathConfirmation {
public:
  enum class Result { Confirmed, NotFound, GaveUp };
  // The limit of v and the values it is made from as is
  static constexpr unsigned MaxOrigins = 8;

  PathConfirmation(Value *V, const SmallPtrSet<Value *, 8> &Aliases,
                   const SmallSetVector<Value *, 16> &Derived,
                   const SmallVector<Instruction *, 8> &Accesses)
      : Def(dyn_cast<Instruction>(V)),
        AccessSet(Accesses.begin(), Accesses.end()) {
    // v and the values it is made from as is (v = rb_io_taint_check(x)), the
    // last of which, the origin, is where the paths start: these are v once
    // v is defined
    SmallVector<Value *, MaxOrigins> Chain;
    for (Value *X = V;;) {
      Chain.push_back(X);
      auto *CB = dyn_cast<CallBase>(X);
      // A constant given is not an object, made on no path
      if (!CB || !returnsFirstArgument(*CB) ||
          isa<Constant>(CB->getArgOperand(0)))
        break;
      if (Chain.size() >= MaxOrigins) {
        Overflow = true;
        return;
      }
      X = CB->getArgOperand(0);
    }
    Origin = Chain.back();
    // The instructions, and v and its origin even if not instructions (an
    // argument, or a constant expression): another argument is not computed
    // on the paths, so it would never be taken as v
    auto Track = [&](Value *X) {
      if (isa<Instruction>(X) || is_contained(Chain, X))
        if (!TrackedIndex.count(X) && Tracked.size() < MaxTracked) {
          TrackedIndex[X] = Tracked.size();
          Tracked.push_back(X);
        }
    };
    // Only the values with the same bits as v keep it alive in a slot: a
    // pointer into v there (source_current in rb_str_casemap) does not
    auto TrackSameBits = [&](Value *X) {
      Track(X);
      SameBits.insert(X);
    };
    TrackSameBits(V);
    for (Value *X : Aliases)
      TrackSameBits(X);
    for (Value *X : Derived)
      Track(X);
    // The slots that may hold v: the slot v is loaded from, and those stored
    // a tracked value, including a value loaded from such a slot
    // (link_orig = link)
    auto AddSlot = [&](AllocaInst *Slot) {
      if (SlotIndex.count(Slot))
        return;
      if (Slots.size() >= MaxSlots) {
        Overflow = true;
        return;
      }
      SlotIndex[Slot] = Slots.size();
      Slots.push_back(Slot);
      for (User *SU : Slot->users())
        if (auto *LI = dyn_cast<LoadInst>(SU);
            LI && LI->getPointerOperand() == Slot)
          TrackSameBits(LI);
    };
    for (Value *X : Chain)
      TrackSameBits(X);
    if (auto *LI = dyn_cast<LoadInst>(Origin))
      if (auto *Slot = dyn_cast<AllocaInst>(LI->getPointerOperand());
          Slot && isInMemory(Slot))
        AddSlot(Slot);
    for (unsigned I = 0; I < Tracked.size() && !Overflow; ++I) {
      for (User *U : Tracked[I]->users()) {
        auto *SI = dyn_cast<StoreInst>(U);
        if (!SI || SI->getValueOperand() != Tracked[I] ||
            !SameBits.count(Tracked[I]))
          continue;
        AllocaInst *Slot = resolveSlot(SI->getPointerOperand());
        if (Slot && !hasUnknownStores(Slot) &&
            (SI->isVolatile() || isInMemory(Slot)))
          AddSlot(Slot);
      }
    }
    if (Overflow)
      return;
    if (Tracked.size() >= MaxTracked)
      Overflow = true;
    // At the origin, only it is v, and the slot it is loaded from holds it
    InitialCarried = bit(Origin);
    if (auto *LI = dyn_cast<LoadInst>(Origin))
      if (auto *Slot = dyn_cast<AllocaInst>(LI->getPointerOperand()))
        if (auto It = SlotIndex.find(Slot); It != SlotIndex.end())
          InitialSlots = uint64_t(1) << It->second;
    for (AllocaInst *Slot : Slots) {
      const SlotUses &Uses = collectSlotUses(Slot);
      // Slots with unknown stores are not in memory, so not added
      assert(!Uses.Incomplete && "slot with unknown stores tracked");
      uint64_t SlotBit = uint64_t(1) << SlotIndex[Slot];
      for (Instruction *Addr : Uses.Addresses)
        if (!AddrIndex.count(Addr)) {
          if (AddrIndex.size() >= MaxAddresses) {
            Overflow = true;
            return;
          }
          AddrIndex[Addr] = AddrIndex.size();
        }
      for (auto &[SI, Exact] : Uses.Stores)
        (Exact ? ExactStores : MayStores)[SI] |= SlotBit;
      for (CallBase *CB : Uses.Calls)
        CallTakes[CB] |= SlotBit;
    }
  }

  Result confirm(Instruction *C, Instruction *&Use) {
    if (Overflow)
      return Result::GaveUp;
    this->C = C;
    Seen.clear();
    Worklist.clear();
    Steps = 0;
    auto *OriginDef = dyn_cast<Instruction>(Origin);
    const BasicBlock *StartBB =
        OriginDef ? OriginDef->getParent()
                  : &C->getFunction()->getEntryBlock();
    // v is defined when the paths start at it
    // The addresses not computed yet on the path may point to the slots
    State Start{InitialSlots, InitialCarried, ~uint64_t(0), false,
                Origin == Def || !Def};
    BasicBlock::const_iterator It =
        OriginDef ? std::next(OriginDef->getIterator()) : StartBB->begin();
    if (OriginDef && isa<PHINode>(OriginDef))
      It = StartBB->getFirstNonPHIIt();
    if (scan(StartBB, It, Start, Use))
      return Result::Confirmed;
    while (!Worklist.empty()) {
      if (++Steps > MaxSteps || ++TotalSteps > MaxTotalSteps)
        return Result::GaveUp;
      auto [BB, S] = Worklist.pop_back_val();
      if (scan(BB, BB->getFirstNonPHIIt(), S, Use))
        return Result::Confirmed;
    }
    return Result::NotFound;
  }

private:
  // The limits of the slots and the values tracked, and of the blocks
  // scanned for one call and for all the calls of one v
  static constexpr unsigned MaxSlots = 32, MaxTracked = 64,
                            MaxSteps = 200000, MaxTotalSteps = 1000000,
                            MaxAddresses = 64;

  struct State {
    uint64_t Slots;
    uint64_t Carried;
    // Whether each address of the slots (AddrIndex) may point to them
    uint64_t Addrs;
    bool Exposed;
    // Whether v has been defined on the path: a call before it, between the
    // origin and v, does not count
    bool Defined;
  };

  uint64_t bit(const Value *X) const {
    auto It = TrackedIndex.find(X);
    return It == TrackedIndex.end() ? 0 : uint64_t(1) << It->second;
  }

  // Whether the pointer P may point to the slots in S: a slot itself, an
  // address of them that may on the path, or a pointer unknown (as a
  // store writing elsewhere may reach it)
  bool mayPointToSlots(const State &S, const Value *P) const {
    if (auto *AI = dyn_cast<AllocaInst>(P); AI && SlotIndex.count(AI))
      return true;
    if (auto It = AddrIndex.find(P); It != AddrIndex.end())
      return S.Addrs & (uint64_t(1) << It->second);
    return !isa<Argument, Constant>(P);
  }
  // Like mayPointToSlots, but a value that is not an address of the slots
  // does not point to them (an incoming value of a phi of addresses)
  bool isAddressOfSlots(const State &S, const Value *P) const {
    if (auto *AI = dyn_cast<AllocaInst>(P); AI && SlotIndex.count(AI))
      return true;
    if (auto It = AddrIndex.find(P); It != AddrIndex.end())
      return S.Addrs & (uint64_t(1) << It->second);
    return false;
  }
  bool carried(const State &S, const Value *X) const {
    return S.Carried & bit(X);
  }

  // Whether X, computed now from its operands in S, is derived from v
  bool computesFromCarried(const State &S, const Instruction *X) const {
    if (auto *LI = dyn_cast<LoadInst>(X)) {
      if (auto *Slot = dyn_cast<AllocaInst>(LI->getPointerOperand()))
        if (auto It = SlotIndex.find(Slot); It != SlotIndex.end())
          return S.Slots & (uint64_t(1) << It->second);
      return carried(S, LI->getPointerOperand());
    }
    if (auto *CB = dyn_cast<CallBase>(X))
      return (returnsFirstArgument(*CB) && carried(S, CB->getArgOperand(0))) ||
             (returnsMemoryOwnedByArgument(*CB) &&
              any_of(CB->args(),
                     [&](const Use &Arg) { return carried(S, Arg.get()); }));
    if (auto *SI = dyn_cast<SelectInst>(X))
      return carried(S, SI->getTrueValue()) ||
             carried(S, SI->getFalseValue());
    return any_of(X->operands(), [&](const Use &Op) {
      return carried(S, Op.get());
    });
  }

  // Whether the access U goes through a pointer derived from v
  bool accessesThroughCarried(const State &S, const Instruction *U) const {
    if (auto *LI = dyn_cast<LoadInst>(U))
      return carried(S, LI->getPointerOperand());
    if (auto *SI = dyn_cast<StoreInst>(U))
      return carried(S, SI->getPointerOperand());
    if (auto *CB = dyn_cast<CallBase>(U))
      return any_of(CB->args(), [&](const Use &A) { return carried(S, A.get()); });
    return false;
  }

  // Scans BB from It in S. Returns true when the report is confirmed.
  bool scan(const BasicBlock *BB, BasicBlock::const_iterator It, State S,
            Instruction *&Use) {
    for (; It != BB->end(); ++It) {
      const Instruction *I = &*It;
      // An exposed path reaching an access, including C itself again (in a
      // loop), through a pointer derived from v
      if (S.Exposed && AccessSet.count(I) && accessesThroughCarried(S, I)) {
        Use = const_cast<Instruction *>(I);
        return true;
      }
      if (I == C && !S.Exposed && S.Defined && !S.Slots) {
        S.Exposed = true;
        if (AccessSet.count(I) && accessesThroughCarried(S, I)) {
          Use = const_cast<Instruction *>(I);
          return true;
        }
      }
      // After C is checked: a call storing to a slot does so when it returns
      if (auto T = CallTakes.find(I); T != CallTakes.end())
        S.Slots &= ~T->second;
      if (auto *SI = dyn_cast<StoreInst>(I)) {
        const Value *W = SI->getValueOperand();
        bool StoresV = SameBits.count(W) && carried(S, W);
        if (auto E = ExactStores.find(SI); E != ExactStores.end())
          S.Slots = StoresV ? (S.Slots | E->second) : (S.Slots & ~E->second);
        // A store that may write elsewhere does not put v in the slots, but
        // may take it out, when its address may point to them on the path
        if (auto E = MayStores.find(SI); E != MayStores.end() && !StoresV &&
            mayPointToSlots(S, SI->getPointerOperand()))
          S.Slots &= ~E->second;
      }
      else if (auto *II = dyn_cast<IntrinsicInst>(I);
               II && II->getIntrinsicID() == Intrinsic::lifetime_end) {
        if (auto *Slot = dyn_cast<AllocaInst>(II->getArgOperand(
                II->arg_size() - 1)))
          if (auto E = SlotIndex.find(Slot); E != SlotIndex.end())
            S.Slots &= ~(uint64_t(1) << E->second);
      }
      if (uint64_t B = bit(I))
        S.Carried = computesFromCarried(S, I) ? (S.Carried | B)
                                              : (S.Carried & ~B);
      if (I == Def)
        S.Defined = true;
      if (auto It = AddrIndex.find(I);
          It != AddrIndex.end() && !isa<PHINode>(I)) {
        // A load from a holder or an integer converted back is unknown
        bool May = isa<LoadInst, IntToPtrInst>(I) ||
                   any_of(I->operands(), [&](const llvm::Use &Op) {
                     return isAddressOfSlots(S, Op.get());
                   });
        uint64_t B = uint64_t(1) << It->second;
        S.Addrs = May ? (S.Addrs | B) : (S.Addrs & ~B);
      }
    }
    for (const BasicBlock *Succ : successors(BB)) {
      State Next = S;
      // The phis of Succ take the incoming values from BB at once
      uint64_t NewCarried = Next.Carried;
      for (const PHINode &PN : Succ->phis())
        if (uint64_t B = bit(&PN)) {
          bool In = carried(S, PN.getIncomingValueForBlock(BB));
          NewCarried = In ? (NewCarried | B) : (NewCarried & ~B);
        }
      Next.Carried = NewCarried;
      uint64_t NewAddrs = Next.Addrs;
      for (const PHINode &PN : Succ->phis())
        if (auto It = AddrIndex.find(&PN); It != AddrIndex.end()) {
          uint64_t B = uint64_t(1) << It->second;
          bool In = isAddressOfSlots(S, PN.getIncomingValueForBlock(BB));
          NewAddrs = In ? (NewAddrs | B) : (NewAddrs & ~B);
        }
      Next.Addrs = NewAddrs;
      if (Seen.insert({Succ, Next.Slots, Next.Carried, Next.Addrs,
                       unsigned(Next.Exposed) | unsigned(Next.Defined) << 1})
              .second)
        Worklist.push_back({Succ, Next});
    }
    return false;
  }

  Instruction *Def;
  Instruction *C = nullptr;
  SmallPtrSet<const Instruction *, 8> AccessSet;
  SmallVector<Value *, 16> Tracked;
  DenseMap<const Value *, unsigned> TrackedIndex;
  SmallPtrSet<const Value *, 16> SameBits;
  SmallVector<AllocaInst *, 4> Slots;
  DenseMap<const AllocaInst *, unsigned> SlotIndex;
  // The slots that each store writes exactly, or may write
  DenseMap<const StoreInst *, uint64_t> ExactStores, MayStores;
  DenseMap<const Value *, unsigned> AddrIndex;
  DenseMap<const Instruction *, uint64_t> CallTakes;
  uint64_t InitialSlots = 0, InitialCarried = 0;
  Value *Origin = nullptr;
  bool Overflow = false;
  unsigned Steps = 0, TotalSteps = 0;
  SmallVector<std::pair<const BasicBlock *, State>, 32> Worklist;
  DenseSet<std::tuple<const BasicBlock *, uint64_t, uint64_t, uint64_t,
                      unsigned>>
      Seen;
};

// A module pass, since whether an argument is kept alive depends on the
// callers in the module
struct GCGuardCheckPass : PassInfoMixin<GCGuardCheckPass> {
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &MAM) {
    auto &FAM =
        MAM.getResult<FunctionAnalysisManagerModuleProxy>(M).getManager();
    SlotUsesCache Slots;
    GCFiles GC(M);
    CallerAnalysis CA(FAM, GC);
    GCEffects GE(M, FAM, GC);
    for (Function &F : M)
      if (!F.isDeclaration())
        checkFunction(F, FAM, CA, GE);
    return PreservedAnalyses::all();
  }

  static void checkFunction(Function &F, FunctionAnalysisManager &FAM,
                            CallerAnalysis &CA, GCEffects &GE) {
    auto &DT = FAM.getResult<DominatorTreeAnalysis>(F);
    const Reachability &R = CA.reachabilityOf(F);
    SmallVector<CallBase *, 16> GCCalls;
    SmallVector<IntToPtrInst *, 16> Bases;
    for (Instruction &I : instructions(F)) {
      if (auto *CB = dyn_cast<CallBase>(&I); CB && GE.mayTriggerGC(*CB))
        GCCalls.push_back(CB);
      else if (auto *ITP = dyn_cast<IntToPtrInst>(&I))
        Bases.push_back(ITP);
    }

    SmallPtrSet<Value *, 8> Reported;
    for (IntToPtrInst *Base : Bases) {
      Value *V = Base->getOperand(0);
      if (Reported.contains(V))
        continue;
      auto Derived = collectDerivedPointers(Base);
      auto Accesses = collectDerivedAccesses(Derived);
      if (!isUsedAsRubyObject(Accesses))
        continue;
      // An access at a constant offset from v keeps v alive by itself
      auto Aliases = collectValueAliases(V, &DT, Base);
      erase_if(Accesses, [&](Instruction *I) {
        return accessesAtConstantOffsetFrom(I, Aliases);
      });
      std::optional<PathConfirmation> PC;
      for (CallBase *C : GCCalls) {
        if (!R.reaches(Base, C) || isConstantAt(V, *C, DT) ||
            isLiveAt(V, C, DT, *Base, R, CA))
          continue;
        // An access in the next iteration of a loop may be through a new
        // pointer, or one carried from this iteration
        CarriedValues Carried(
            V, C,
            [&](const Value *X) {
              return Derived.contains(const_cast<Value *>(X));
            },
            R);
        auto *Use = find_if(Accesses, [&](Instruction *U) {
          return Carried.isAccessToValueAtC(U);
        });
        if (Use == Accesses.end())
          continue;
        // Drop the report unless it holds on one path
        if (!PC)
          PC.emplace(V, Aliases, Derived, Accesses);
        Instruction *PathUse = nullptr;
        auto Res = PC->confirm(C, PathUse);
        if (Res == PathConfirmation::Result::NotFound)
          continue;
        bool Confirmed = Res == PathConfirmation::Result::Confirmed;
        CallBase *PassedBy = nullptr;
        if (FreshOnly) {
          auto Fresh = CA.freshSource(V);
          if (!Fresh) {
            Reported.insert(V);
            break;
          }
          if (CA.isWrittenToKeptBefore(V, Aliases, C, R))
            continue;
          PassedBy = *Fresh;
        }
        report(F, V, *C, Confirmed ? *PathUse : **Use, !Confirmed, PassedBy);
        Reported.insert(V);
        break;
      }
    }
  }
  static bool isRequired() { return true; }
};

} // namespace

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
  return {LLVM_PLUGIN_API_VERSION, "GCGuardCheck", "0.1", [](PassBuilder &PB) {
            PB.registerPipelineParsingCallback(
                [](StringRef Name, ModulePassManager &MPM,
                   ArrayRef<PassBuilder::PipelineElement>) {
                  if (Name != "gc-guard-check")
                    return false;
                  MPM.addPass(GCGuardCheckPass());
                  return true;
                });
          }};
}
