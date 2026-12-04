# Usage: python3 -I evaluate.py SRC ORACLE.tsv REPORTS...
# A report matches a site when it is in the site's function (or one listed
# in also_reported_in), when the pointer is used inside the function's lines,
# or when it is passed by the function. A location is where the pointer is
# used or where the call that may GC is.
# Reports matching a pattern in spurious.txt (site id, tab, regex) do not
# match that site: they are about other values in its function. Recall counts
# valid sites.
import sys, re, os
src, oracle_path, report_paths = sys.argv[1], sys.argv[2], sys.argv[3:]
here = os.path.dirname(oracle_path) or '.'
spurious = {}
for l in open(f'{here}/spurious.txt'):
    if l.strip():
        sid, rx = l.rstrip('\n').split('\t')
        spurious.setdefault(sid, []).append(re.compile(rx))

def func_range(path, name):
    lines = open(f'{src}/{path}').read().split('\n')
    for i, l in enumerate(lines):
        if re.match(rf'^(?:[A-Za-z_].*[\s*])?{re.escape(name)}\s*\(', l) and not l.rstrip().endswith(';'):
            for j in range(i, len(lines)):
                if lines[j].startswith('}'):
                    return i + 1, j + 1
    return None

sites = []
for row in open(oracle_path):
    if row.startswith('#') or not row.strip():
        continue
    sid, group, path, fn, value, source, status, also = row.rstrip('\n').split('\t')
    fns = {fn} | (set(also.split(',')) if also != '-' else set())
    sites.append(dict(id=sid, group=group, path=path, fn=fn, fns=fns, value=value,
                      status=status, range=func_range(path, fn), hits=[]))

pat = re.compile(r'^gc-guard-check: (\S+): .* is used at (\S+):(\d+) after (?:indirect call|call to \S+) at (\S+):(\d+) ')
reports = []
for rp in report_paths:
    for line in open(rp):
        m = pat.match(line)
        if not m:
            continue
        fn = m.group(1)
        # where the pointer is used, and where the call that may GC is
        locs = [(m.group(2), int(m.group(3))), (m.group(4), int(m.group(5)))]
        r = dict(text=line.rstrip('\n'), sites=[])
        for s in sites:
            if any(rx.search(line) for rx in spurious.get(s['id'], [])):
                continue
            in_fn = fn in s['fns']
            in_lines = s['range'] and any(
                p.endswith('/' + s['path']) and s['range'][0] <= l <= s['range'][1]
                for p, l in locs)
            passed = f'[passed by {s["fn"]} at ' in line
            if in_fn or in_lines or passed:
                s['hits'].append(r); r['sites'].append(s['id'])
        reports.append(r)

for g in ('own', 'ext'):
    gs = [s for s in sites if s['group'] == g and s['status'] == 'valid']
    print(f'{g} (valid): {sum(1 for s in gs if s["hits"])}/{len(gs)} reported')
ms = [s for s in sites if s['status'] == 'move']
print(f'move (only when objects may move): {sum(1 for s in ms if s["hits"])}/{len(ms)} reported')
matched = [r for r in reports if any(next(s for s in sites if s['id'] == i)['status'] in ('valid', 'move') for i in r['sites'])]
print(f'reports: {len(reports)} (at valid or move sites {len(matched)}, elsewhere {len(reports) - len(matched)})')
print()
for s in sites:
    mark = 'FOUND ' if s['hits'] else 'missed'
    print(f'{mark} {s["status"]:10} {s["id"]} {s["fn"]} {s["value"]} [{len(s["hits"])}]')
if os.environ.get('SHOW_OTHERS'):
    print('\n# reports elsewhere')
    for r in reports:
        if r not in matched:
            print(('[' + ','.join(r['sites']) + '] ' if r['sites'] else '') + r['text'])
