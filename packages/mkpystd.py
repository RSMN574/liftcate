#!/usr/bin/env python3
"""Writes pystd.pkg from the /lib modules built into lc_fs.cpp (enum, abc, io, datetime), for the
2 MB and 1 MB builds, which leave them out to save flash: `apt install pystd` there."""
import os, re
here = os.path.dirname(os.path.abspath(__file__))
src = open(os.path.join(here, "..", "lc_fs.cpp"), encoding="utf-8").read()
out = ["Package: pystd", "Version: 1.0",
       "Description: enum, abc, io and datetime for Python (built in on 4 MB+ boards)"]
for name in ["enum", "abc", "io", "datetime"]:
    m = re.search(r'ensureFile\("/lib/%s\.py", F\(R"PY\((.*?)\)PY"\)' % name, src, re.S)
    out.append("=== /lib/%s.py" % name)
    out.append(m.group(1).rstrip("\n"))
open(os.path.join(here, "pystd.pkg"), "w", encoding="utf-8").write("\n".join(out) + "\n")
