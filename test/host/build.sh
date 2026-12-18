#!/bin/bash
# test/host/build.sh CORE OUT : builds liftcate as a Linux program with the ESP8266 core's host
# emulation (CORE = .../packages/esp8266/hardware/esp8266/3.1.2). The binary appears in
# CORE/tests/host/bin/liftcate/liftcate. Only test shims are applied, to a copy in OUT.
set -e
CORE=$(cd "$1" && pwd); OUT=$(mkdir -p "$2" && cd "$2" && pwd)
HERE=$(cd "$(dirname "$0")" && pwd); SRC=$(cd "$HERE/../.." && pwd)
S=$OUT/liftcate
mkdir -p $S
cp $SRC/*.cpp $SRC/*.h $SRC/*.ino $HERE/host_shim.cpp $HERE/host_sha.cpp $S/
# the host emulation: report closed sockets like lwIP, no duplicate strlcpy
H=$CORE/tests/host/common
grep -q "liftcate tests" $H/ClientContextSocket.cpp || python3 - "$H" <<'E'
import sys
h=sys.argv[1]
p=h+'/ClientContextSocket.cpp'; s=open(p).read()
s=s.replace("        // connection closed\n        // nothing is read\n        return 0;","        // connection closed (liftcate tests: report it like lwIP does once the data is read)\n        return ccinbufsize ? 0 : -1;",1)
s=s.replace("ssize_t mockWrite(int sock, const uint8_t* data, size_t size, int timeout_ms)\n{\n","ssize_t mockWrite(int sock, const uint8_t* data, size_t size, int timeout_ms)\n{\n    if (sock < 0) return -1;  // liftcate tests: closed socket\n",1)
open(p,'w').write(s)
p=h+'/mock.h'; s=open(p).read()
s=s.replace("    size_t strlcat(char* dst, const char* src, size_t size);\n    size_t strlcpy(char* dst, const char* src, size_t size);","//    size_t strlcat(char* dst, const char* src, size_t size);\n//    size_t strlcpy(char* dst, const char* src, size_t size);")
open(p,'w').write(s)
E
cd $S && python3 - <<'E'
import re, glob
s=open('lc_auth.cpp').read()
s=s.replace('#include <Hash.h>','static String sha1(const String& x){ uint32_t h=2166136261u; for(unsigned i=0;i<x.length();i++){h^=(uint8_t)x[i];h*=16777619u;} return String(h,HEX);}')
open('lc_auth.cpp','w').write(s)
s=open('lc_cmds_net.cpp').read()
s=s.replace('#include <ESP8266httpUpdate.h>','')
s=re.sub(r'  ESPhttpUpdate.rebootOnUpdate\(false\);.*?\n  return 1;\n\}', '  out.println("ota: not available in the emulator"); (void)insecure; return 1;\n}', s, flags=re.S)
open('lc_cmds_net.cpp','w').write(s)
m=open('lc_main.cpp').read()
for a in sorted(glob.glob('app_*.cpp')): m+='\n'+open(a).read()
open('lc_main.cpp','w').write(m)
E
# BearSSL for the host (the released core has no source for it): ssh, sha256sum and VNC need it
B=$CORE/tools/sdk/ssl/bearssl
if [ ! -f $B/build/libbearssl.a ]; then
  [ -f $B/README.txt ] || { rm -rf $B; git clone -q --depth 1 https://github.com/earlephilhower/bearssl-esp8266 $B; }
  make -C $B -j"$(nproc)" >/dev/null
fi
cd $CORE/tests/host && make FORCE32=0 -j"$(nproc)" USERCFLAGS="-I$S -DLC_WITH_TLS=0 -DLC_WITH_OTA=0 -DLC_WITH_MDNS=0" \
  USERCXXSOURCES="$(ls $S/lc_*.cpp $S/host_shim.cpp $S/host_sha.cpp | tr '\n' ' ')" $S/liftcate
ls -l $CORE/tests/host/bin/liftcate/liftcate
