#!/usr/bin/env python3
# upload.html -> upload_html.h (the page Game Hub serves to the PC). Run after editing upload.html.
import os
d = os.path.dirname(os.path.abspath(__file__))
s = open(os.path.join(d, 'upload.html'), encoding='utf-8').read()
out = ['/* generated from upload.html by embed.py: edit upload.html, then run embed.py */', 'static const char UPLOAD_HTML[] =']
for line in s.split('\n'):
    out.append('\t"' + line.replace('\\', '\\\\').replace('"', '\\"') + '\\n"')
out[-1] += ';'
open(os.path.join(d, 'upload_html.h'), 'w').write('\n'.join(out) + '\n')
