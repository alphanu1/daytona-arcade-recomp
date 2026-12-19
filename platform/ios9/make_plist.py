#!/usr/bin/env python3
"""usage: make_plist.py SET OUT.plist  -> the app's Info.plist for ROM set `daytona` or `daytona93`."""
import plistlib, sys
s, out = sys.argv[1], sys.argv[2]
d = plistlib.load(open('platform/ios9/Info.plist', 'rb'))
d['CFBundleExecutable'] = s
if s == 'daytona93':
    d['CFBundleIdentifier'] = 'com.sega.daytonausa93'
    d['CFBundleName'] = d['CFBundleDisplayName'] = 'Daytona USA 93'
plistlib.dump(d, open(out, 'wb'), fmt=plistlib.FMT_XML)
