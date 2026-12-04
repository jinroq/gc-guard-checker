# Evaluation

The precision and the recall of gc-guard-check in the top README are
measured here: on CRuby with the guards added by past fixes of missing
`RB_GC_GUARD` removed, how many of those sites it finds, and how many of
its reports are at them.

```sh
cmake --build build
evaluation/run.sh ~/src/ruby /tmp/gc-guard-eval
```

`run.sh` takes CRuby at ab4a5d7059 from the given repository, applies
`remove-guards.patch`, builds it with clang, runs the checker file by file
(`tool/run-cruby.sh`), on the core linked, and on each extension linked, in
the default mode and with `-gc-guard-check-fresh-only`, and writes
`results/eval-{perfile,normal,fresh}.txt`. A second run with the same
directory reuses the sources and the build. Each result starts with:

```
own (valid): 21/21 reported
ext (valid): 12/12 reported
move (only when objects may move): 7/7 reported
reports: 435 (at valid or move sites 61, elsewhere 374)
```

followed by each site, `FOUND` or `missed`, with the number of reports at
it. With `SHOW_OTHERS=1`, `evaluate.py` also lists the reports elsewhere.

## Files

- `remove-guards.patch`: removes from ab4a5d7059 the guards of the sites in
  `oracle.tsv` (with their comments), restoring the code before the fixes
  where they changed more than the guard. The sites fixed after ab4a5d7059
  (those whose `source` is only a pull request, open when the sites were
  collected) need nothing removed.
- `oracle.tsv`: the sites. `own` are fixes found with this checker, `ext`
  are fixes by others in 2026. `status` is `valid` for a missing guard that
  may let an object be freed while in use (the target of the checker), and
  `move` for one that matters only when objects may move (compaction);
  `defensive` (no hazard in the compiled code), `outside` (not a value the
  checker follows) and `unverified` are not counted. `also_reported_in`
  lists other functions whose reports count for the site (the function the
  use is inlined into).
- `spurious.txt`: reports in the function of a site that are about another
  value (site id, tab, regular expression), not counted for it.
- `evaluate.py`: matches the reports to the sites. A report counts for a
  site when it is in the site's function, when the use or the call is in
  its lines, or when the value is passed by it.
- `labels-fresh.tsv`: the reports with `-gc-guard-check-fresh-only` that
  are not at a site, by function, after reading the code: `real` (a missing
  guard), `contrived` (only with an unusual `#to_io` and the like), `fp`
  (false), `unclear`, and the site missed (`out-of-scope-fresh`). The
  categories of the shapes: `B-getter` (returned by a function that returns what it is given or what
  an object holds), `C-local` (a buffer of the frame), `D-constptr` (passed
  by a const pointer), `E` (a new object from a conversion), `F-stored`
  (written to an object before the call), `H-owner` (held by an object the
  checker does not see), `J-nogc` (the call does not trigger GC),
  `infeasible` (the path is not taken).

The sites were chosen and judged by reading each fix and the code at
ab4a5d7059; a site is only as right as that reading.
