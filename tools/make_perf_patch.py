from pathlib import Path
import difflib, hashlib
root = Path('experiments/stage4-perf')
old = root/'snapshot-baseline'/'src'; new = root/'src'
names = sorted(set(p.name for p in old.glob('*') if p.is_file()) | set(p.name for p in new.glob('*') if p.is_file()))
out=[]; stats=[]
for n in names:
    a=(old/n).read_text(encoding='utf-8').splitlines(keepends=True) if (old/n).exists() else []
    b=(new/n).read_text(encoding='utf-8').splitlines(keepends=True) if (new/n).exists() else []
    if a==b: continue
    d=list(difflib.unified_diff(a,b,fromfile=f'a/src/{n}' if a else '/dev/null',tofile=f'b/src/{n}' if b else '/dev/null',n=3))
    out.append(f'diff --git a/src/{n} b/src/{n}\n')
    if not a: out.append('new file mode 100644\n')
    if not b: out.append('deleted file mode 100644\n')
    out.extend(d)
    added=sum(1 for l in d if l.startswith('+') and not l.startswith('+++')); removed=sum(1 for l in d if l.startswith('-') and not l.startswith('---'))
    stats.append((n,added,removed,hashlib.sha256((new/n).read_bytes()).hexdigest()[:16] if b else '-'))
Path('reports/stage4-perf/stage4-perf-src.patch').write_bytes(''.join(out).encode('utf-8'))
print('patch bytes',sum(len(x.encode()) for x in out))
for s in stats: print(s)

