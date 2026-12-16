set -e
cd ~/feed
mkdir -p ~/prof
g++ -std=c++20 -O3 -DNDEBUG -g -no-pie $(for d in core book venue reference feed replay; do echo -I$d/include; done) -I. -Ibenchmarks -DAGORA_BUILD_TYPE='"p"' -DAGORA_COMPILER_ID='"g"' -DAGORA_COMPILER_VERSION='"1"' -DAGORA_CXX_FLAGS='""' ~/prof/profile.cpp $(find core feed reference venue benchmarks -name '*.cpp' -path '*src*') -o ~/prof/p
for w in w1-10k w1-100k w2-100k; do
  taskset -c 2 ~/prof/p $w 20 > ~/prof/$w.pc
  python3 - ~/prof/$w.pc ~/prof/p <<'P'
import sys,subprocess,collections,re
pcs=[l.strip() for l in open(sys.argv[1])]
own=[p for p in pcs if int(p,16)<0x10000000]
out=subprocess.run(['addr2line','-Cfe',sys.argv[2],'-i','-a',*()],input='\n'.join(sorted(set(own))),capture_output=True,text=True).stdout
name={};cur=None;fr=[]
for l in out.splitlines():
    if re.fullmatch('0x[0-9a-f]+',l): cur=int(l,16);name[cur]=[]
    else: name[cur].append(l)
def cat(p):
    if int(p,16)>=0x10000000: return 'malloc/free (libc)'
    f=name[int(p,16)]; s=' '.join(f[0::2])
    ln=[x for x in f[1::2] if 'reconstructor.cpp' in x]
    where='line '+ln[0].split(':')[-1].split()[0] if ln else '-'
    if 'operator new' in s or 'operator delete' in s: return 'malloc/free (libc)'
    if '_Hashtable' in s or 'unordered_map' in s: k='order index (unordered_map)'
    elif '_Rb_tree' in s or 'std::map' in s: k='price levels (map)'
    elif 'list' in s: k='queue (list)'
    else: k='other'
    return k
c=collections.Counter(map(cat,pcs)); n=len(pcs)
print(sys.argv[1].split('/')[-1],n,'samples',{k:f'{100*v/n:.0f}%' for k,v in c.most_common()})
P
done
