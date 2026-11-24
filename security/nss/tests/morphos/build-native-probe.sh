#!/bin/bash
set -euo pipefail
task_dir=$(cd "$(dirname "$0")" && pwd)
task_platform=$(cd "$task_dir/../../../.." && pwd)
source "$task_platform/../../../env.sh"
task_include="$task_platform/../obj-morphos/dist/include"
task_out=${1:?usage: build-native-probe.sh OUTPUT_DIRECTORY}
mkdir -p "$task_out"
for mode in service missing; do
    task_define=()
    if [ "$mode" = missing ]; then task_define=(-DRNG_TEST_MISSING); fi
    ppc-morphos-gcc -noixemul -O2 -Wall -Werror -D_NO_PPCINLINE -DMORPHOS_PORT_NO_LEGACY_MACROS -DNO_NSPR_10_SUPPORT "${task_define[@]}" -I"$task_include/nss" -I"$task_include/private/nss" -I"$task_include/nspr" "$task_dir/native_probe.c" -laboxstubs -o "$task_out/rng-$mode"
done
