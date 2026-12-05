# Список функций libSystem, которых не хватает программам из папки (llvm-nm -m). Запуск: python3 tools/scan_imports.py <корень песочницы>
# Нужен build/libSystem.tbd (make). Скрипт — для разработки, в релиз не входит.
import subprocess, sys, os, re, collections
root=sys.argv[1]
tbd=open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'build', 'libSystem.tbd')).read()
known=set(re.findall(r"'([^']+)'|\b(_[A-Za-z0-9_$]+)\b", tbd.split('symbols:')[1].split(']')[0]) and [a or b for a,b in re.findall(r"'([^']+)'|(\b_[A-Za-z0-9_$]+\b)", tbd.split('symbols:')[1].split(']')[0])])
known=set(known)
print("известных символов:",len(known),file=sys.stderr)
sysl=('libSystem','libc','libm','libpthread','libdl','libsystem_c','libsystem_kernel','libsystem_pthread','libsystem_malloc','libresolv','libc++','libc++abi','libobjc','libz','libiconv')
miss=collections.defaultdict(set); frameworks=collections.defaultdict(set); other=collections.defaultdict(set)
files=[]
for d,_,fs in os.walk(root):
    for f in fs:
        p=os.path.join(d,f)
        if os.path.islink(p) or os.path.getsize(p)<4096: continue
        try:
            with open(p,'rb') as h:
                if h.read(4)!=b'\xcf\xfa\xed\xfe': continue
        except: continue
        files.append(p)
print("Mach-O файлов:",len(files),file=sys.stderr)
for i in range(0,len(files),200):
    batch=files[i:i+200]
    r=subprocess.run(['llvm-nm-18','-m','-A']+batch,capture_output=True,text=True)
    for line in r.stdout.splitlines():
        m=re.match(r'(.*?): +\(undefined\) external (\S+) \(from (\S+)\)',line)
        if not m: continue
        f,sym,lib=m.groups()
        pkg=f.split('/opt/local/')[-1].split('/')[0:2]
        sym=re.sub(r'\$(DARWIN_EXTSN|NOCANCEL|UNIX2003|1050|NOCANCEL\$.*)$','',sym)
        if lib=='libSystem' or lib in ('libc','libm','libpthread','libdl','libresolv'):
            if sym not in known and sym!='dyld_stub_binder': miss[sym].add(os.path.basename(f))
        elif lib.startswith('Foundation') or lib in ('CoreFoundation','Security','SystemConfiguration','CoreServices','IOKit','AppKit','CoreGraphics','CoreText','Carbon','DiskArbitration'):
            frameworks[lib].add(sym)
for s,fs in sorted(miss.items(), key=lambda x:-len(x[1])):
    print(f"{len(fs):4d} {s}  ({', '.join(sorted(fs)[:3])})")
print("=== фреймворки ===")
for k,v in sorted(frameworks.items(), key=lambda x:-len(x[1])): print(k,len(v))
