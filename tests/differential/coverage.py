# coverage.py <runs folder>: how often each test, pend bit and operation passed, failed or faulted, and the log
# lines by template with their counts
import sys,glob,re,collections
runs=sys.argv[1]
t=collections.defaultdict(lambda:[0,0,0]); p=collections.defaultdict(lambda:[0,0,0]); ops=collections.Counter(); chk=collections.Counter(); logs=collections.Counter()
for f in glob.glob(runs + '/*.txt'):
    for line in open(f,encoding='utf-8',errors='replace'):
        if re.match(r'\d+ ',line):
            l=re.sub(r'^\d+ ','',line.strip()); l=re.sub(r'mark: \S+','mark: X',l); l=re.sub(r'=\-?[\d.]+','=N',l); l=re.sub(r' t\d+=N','',l)
            logs[l]+=1; continue
        m=re.match(r'alltests t(\d+) yes=(\d+) no=(\d+) av=(\d+)',line)
        if m:
            k=int(m.group(1))
            for i in range(3): t[k][i]+=int(m.group(2+i))
            continue
        m=re.match(r'(allpend2?) (\w+) yes=(\d+) no=(\d+) av=(\d+)',line)
        if m:
            for i in range(3): p[m.group(1)+' '+m.group(2)][i]+=int(m.group(3+i))
            continue
        m=re.match(r'([a-z]+) ',line)
        if m: ops[m.group(1)]+=1
        m=re.match(r'check .* -> (-?\d)',line)
        if m: chk[m.group(1)]+=1
        m=re.match(r'(test|pend) (\S+) .* -> (-?\d)',line)
        if m: chk[m.group(1)+m.group(3)]+=1
print('tests yes/no/av:'); print(' '.join(f't{k}:{v[0]}/{v[1]}/{v[2]}' for k,v in sorted(t.items())))
print('pend:'); print(' '.join(f'{k}:{v[0]}/{v[1]}/{v[2]}' for k,v in sorted(p.items())))
print('ops',dict(ops)); print('check',dict(chk))
for l,c in logs.most_common(): print(c,l)
