#!/usr/bin/env python3
"""usage: make_plist.py SET OUT.plist [gpu]  -> Info.plist for ROM set `daytona` or `daytona93` (CPU or GPU app)."""
import plistlib, sys
s, out = sys.argv[1], sys.argv[2]
gpu = len(sys.argv) > 3 and sys.argv[3] == 'gpu'
d = plistlib.load(open('platform/ios9/Info.plist', 'rb'))
d['CFBundleExecutable'] = s + ('gpu' if gpu else '')
if s == 'daytona93':
    d['CFBundleIdentifier'] = 'com.sega.daytonausa93'
    d['CFBundleName'] = d['CFBundleDisplayName'] = 'Daytona USA 93'
if gpu:
    d['CFBundleIdentifier'] += '.gpu'
    d['CFBundleName'] = d['CFBundleDisplayName'] = d['CFBundleDisplayName'] + ' GPU'
plistlib.dump(d, open(out, 'wb'), fmt=plistlib.FMT_XML)
