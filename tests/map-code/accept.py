"""accept.py <list> <package>...: adds the packages' present code to an accept list of a test.

The editor runs a package's code only when its hash is in the developer's list (docs/map-code.md 9). A test
names a list of its own with MONOLITH_ACCEPTED_MAP_CODE=<list>; never give this script the developer's.
The hash is that of src/mapcode.c: SHA-256 of every file of runtime/ in order of its name (the generated id header
left out), each as its name, a 0 byte, its size in decimal, a 0 byte, and its bytes.
"""
import hashlib
import os
import sys

if len(sys.argv) < 3:
    sys.exit(__doc__)
if os.path.realpath(sys.argv[1]).startswith(os.path.realpath(os.path.expanduser('~/.config'))):
    sys.exit('accept.py: that is the developer\'s settings folder: name a list of the test')
with open(sys.argv[1], 'a') as out:
    for package in sys.argv[2:]:
        name = os.path.basename(package.rstrip('/'))
        folder = os.path.join(package, 'runtime')
        ident = ''.join(c if c.isascii() and c.isalnum() else '_' for c in name)
        h = hashlib.sha256()
        for f in sorted(os.listdir(folder)):
            path = os.path.join(folder, f)
            if f.startswith('.') or f == ident + '_ids.h' or not os.path.isfile(path):
                continue
            data = open(path, 'rb').read()
            h.update(f.encode() + b'\0' + str(len(data)).encode() + b'\0' + data)
        out.write(f'{h.hexdigest()} {name} test\n')
