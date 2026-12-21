#!/bin/bash
# Offline, with the original F101 SDK and a prepared CR2 source tree.
set -euo pipefail
src=$(dirname "$(realpath "$0")")
panel="$src/../../src/bambu_panel"
inc="$panel/bambu/include"
cd "${F101_SDK:?Set F101_SDK to the F101S3 SDK root}/lichee/rtos"
rtos=$PWD
d=$rtos/components/common/thirdparty/network/mbedtls-2.16.0
cc=$(echo "$rtos"/tools/Xuantie-*/bin/riscv64-unknown-elf-gcc)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
cd "$work"
common=(-I"$inc" -std=c11 -Wall -Wextra -Werror)
"$cc" "${common[@]}" -Os -march=rv32imafdc -mabi=ilp32d -fstack-usage -c "$src/framed.c" -o target.obj
"${cc%gcc}size" target.obj
cat target.su
for lib in ssl_ciphersuites ssl_tls ssl_cli; do
    "$cc" -march=rv32imafdc -mabi=ilp32d -Os -I"$d/include" -DCONFIG_APP_BAMBU_PANEL=1 \
        '-DMBEDTLS_CONFIG_FILE="mbedtls/configs/config-xr-mini-cliserv.h"' \
        -DMBEDTLS_KEY_EXCHANGE_ECDHE_PSK_ENABLED -c "$d/library/$lib.c" -o "$lib.obj"
done
"${cc%gcc}nm" ssl_tls.obj | grep ' T mbedtls_ssl_conf_psk$'
gcc "${common[@]}" -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie "$src"/{framed,test_framed}.c -o test_framed
./test_framed
# Host-only: omit the RTOS-specific allocator cache. All cipher and protocol
# implementations are from the SDK. No change to the firmware TLS profile.
sed '/^#define MBEDTLS_BIGNUM_CACHE_ENABLED/d' "$d/include/mbedtls/configs/config-xr-mini-cliserv.h" > host-config.h
flags=(-I. -I"$d/include" -DCONFIG_APP_BAMBU_PANEL=1 '-DMBEDTLS_CONFIG_FILE="host-config.h"' -O1 -ffunction-sections -fdata-sections)
cat > suites.c <<'C'
#include "mbedtls/ssl.h"
#include <stdio.h>
int main(void) {
    int enabled = mbedtls_ssl_ciphersuite_from_id(MBEDTLS_TLS_ECDHE_PSK_WITH_AES_256_CBC_SHA384) != NULL;
    printf("SDK base profile ECDHE-PSK AES256 CBC SHA384 enabled=%d\n",enabled);
}
C
gcc "${flags[@]}" suites.c "$d/library/ssl_ciphersuites.c" -Wl,--gc-sections -o suites
./suites
flags+=(-DMBEDTLS_KEY_EXCHANGE_ECDHE_PSK_ENABLED)
gcc "${flags[@]}" -c "$d"/library/{aes,asn1parse,asn1write,bignum,cipher,cipher_wrap,ctr_drbg,ecdh,ecdsa,ecp,ecp_curves,gcm,md,md5,md_wrap,oid,pem,pk,pk_wrap,pkparse,platform,platform_util,rsa,rsa_internal,sha1,sha256,sha512,ssl_ciphersuites,ssl_cli,ssl_srv,ssl_tls,x509,x509_crt,base64}.c
python3 - "$rtos/../rtos-components/thirdparty/cherry_usb/demo/CherryUSB.h264" <<'PY'
import re, sys
from pathlib import Path
s=Path(sys.argv[1]).read_bytes()
nals=list(re.finditer(b'\x00\x00\x00?\x01',s))
i=next(i for i,m in enumerate(nals) if s[m.end()]&31==1)
assert i>0 and s[nals[i-1].end()]&31==5
Path('keyframe.h264').write_bytes(s[:nals[i].start()])
PY
# Use the exact firmware AU classifier. No Cedar hardware is present here.
sed -n '/^static int classify_annexb(/,/^}/p' "$panel/port/bambu_h264.c" > classifier.inc
gcc "${flags[@]}" -Wall -Wextra -Werror -I"$inc" -I"$rtos/projects/f101s3/ksdiy_f101s3/src/app/Model" "$src/loopback.c" "$src/framed.c" ./*.o -Wl,--gc-sections -lssl -lcrypto -o loopback
./loopback
