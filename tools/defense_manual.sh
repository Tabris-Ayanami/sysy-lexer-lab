#!/usr/bin/env bash
# 与答辩讲义第 10 页一致：逐条展示编译、IR 校验、链接和运行。
# 从脚本位置回到工程根目录，避免从其他目录启动时找不到文件。
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
mkdir -p evidence_lab4/live

# 本工程的 -O0 / -O1 决定是否执行自己编写的优化 Pass。
./bin/compiler -llvm -O0 \
  -o evidence_lab4/live/before.ll \
  tests_lab4/positive/phi_loop.sy
LAB_DUMP_DIR=evidence_lab4/live/stages \
  ./bin/compiler -llvm -O1 \
  -o evidence_lab4/live/after.ll \
  tests_lab4/positive/phi_loop.sy

# 校验两份 IR；失败时 set -e 会立刻停止，不继续演示无效结果。
llvm-as evidence_lab4/live/before.ll -o /dev/null
llvm-as evidence_lab4/live/after.ll -o /dev/null

# Clang 以 -O0 链接 SysY 运行库，不借用它的优化功能。
clang -O0 -Wno-override-module \
  evidence_lab4/live/before.ll lib/libsysy_x86.a \
  -o evidence_lab4/live/before.bin
clang -O0 -Wno-override-module \
  evidence_lab4/live/after.ll lib/libsysy_x86.a \
  -o evidence_lab4/live/after.bin

# 两个版本使用相同输入。预期 stdout 都是 48；TOTAL 是运行库计时信息。
printf '16\n' | evidence_lab4/live/before.bin
printf '\n'
printf '16\n' | evidence_lab4/live/after.bin
printf '\n'
