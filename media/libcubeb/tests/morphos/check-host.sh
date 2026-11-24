#!/bin/sh
set -eu
cd "$(dirname "$0")"
probe=$(mktemp -d /tmp/cubeb-ahi-test.XXXXXX)
trap 'rm -rf "$probe"' EXIT HUP INT TERM
ln -s "$PWD/../../include" "$probe/cubeb"
${CC:-cc} ${CFLAGS:-} -std=c11 -UNDEBUG -Wall -Wextra -Werror -pthread -I mock -I "$probe" test_ahi.c -o "$probe/check"
for priority in -128 -5 0 1 7 127; do
  "$probe/check" "$priority"
done
