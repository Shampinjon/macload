#!/usr/bin/env python3
"""mksdk.py <каталог-заголовков> <libSystem.tbd> <выход> — «SDK» для компилятора в песочнице vdk:
заголовки из sdk/include, libSystem.tbd и SDKSettings.json. Формат блоба: на каждый файл
[u32 длина пути][путь][u32 длина данных][данные]."""
import os, struct, sys

inc, tbd, out = sys.argv[1:4]
files = []
for root, _, names in os.walk(inc):
    for n in sorted(names):
        p = os.path.join(root, n)
        files.append(("usr/include/" + os.path.relpath(p, inc).replace(os.sep, "/"), open(p, "rb").read()))
t = open(tbd, "rb").read()
files.append(("usr/lib/libSystem.tbd", t))
files.append(("usr/lib/libSystem.B.tbd", t))
files.append(("SDKSettings.json", b'{"CanonicalName":"macosx26.0","DisplayName":"macOS 26.0","Version":"26.0",'
                                   b'"MaximumDeploymentTarget":"26.0.99","DefaultDeploymentTarget":"26.0"}\n'))
files.sort(key=lambda f: f[0])
with open(out, "wb") as f:
    for path, data in files:
        pb = path.encode()
        f.write(struct.pack("<I", len(pb)) + pb + struct.pack("<I", len(data)) + data)
