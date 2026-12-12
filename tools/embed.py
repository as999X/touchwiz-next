#!/usr/bin/env python3
# embed.py IN.html OUT.h NAME : a web page as a C string (run after editing the page)
import sys
src, out, name = sys.argv[1:4]
s = open(src, encoding='utf-8').read()
lines = ['/* generated from %s by tools/embed.py: edit the page, then run tools/embed.py again */' % src.split('/')[-1], 'static const char %s[] =' % name]
for l in s.split('\n'):
    lines.append('\t"' + l.replace('\\', '\\\\').replace('"', '\\"') + '\\n"')
lines[-1] += ';'
open(out, 'w').write('\n'.join(lines) + '\n')
