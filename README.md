# SysY 编译实验：Lab3 与 Lab4

在原词法、语法实验上，使用 `Lab::CheckedCodeGen` 完成类型检查、LLVM IR 生成和张量扩展，使用 `Lab::optimize` 完成 IR 优化。新增实现有中文注释。

## 运行

在 Ubuntu/WSL 中进入仓库根目录。已验证环境为 Clang/LLVM 18、GNU Make、Flex、Bison、clang-format、Python 3。

```bash
make -j4

# Lab3：基础、进阶、张量。默认 O0，不启用 Lab4 优化。
python3 tools/check_live.py basic
python3 tools/check_live.py advanced
python3 tools/check_live.py tensor

# 展示源码、生成的 IR、运行输出以及两项错误诊断。
python3 tools/lab3_demo.py all

# Lab4：对比 O0/O1，并查看逐阶段 IR。
python3 run_regression.py --suite optimize
python3 run_demo.py
python3 tools/run_teacher_checks.py
```

单个程序：

```bash
./bin/compiler -semant -o /tmp/example.ast tests_lab3_demo/overview.sy
./bin/compiler -llvm -O0 -o /tmp/example.ll tests_lab3_demo/overview.sy
llvm-as /tmp/example.ll -o /dev/null
clang -O0 /tmp/example.ll lib/sylib.c lib/runtime_state.c -o /tmp/example
/tmp/example
```

例程输出 `5`，退出码为 `0`。`-semant` 使用同一套语义检查，检查成功后输出普通 AST；不再输出旧检查器的类型注记。`-O1` 开启自研优化，目前 `-O2/-O3` 与 `-O1` 相同。

## 代码入口

- `main.cpp`：解析参数，先构造 AST，再调用检查与生成器，最后按优化等级执行优化。
- `middleend/visitor/codegen/checked_values.cpp`：作用域、查找、类型转换、常量求值和数组初始化。
- `checked_expr.cpp`：表达式、数组地址、函数调用。
- `checked_flow.cpp`：函数、声明、条件、循环、break/continue/return、短路求值。
- `checked_tensor.cpp`：张量形状检查、广播、逐元素运算、矩阵乘法、参数与返回缓冲区。
- `middleend/pass/lab_ir_utils.cpp`：CFG、支配关系、清理与优化流水线。
- `lab_mem2reg.cpp`：简单/完整 mem2reg，插入 phi 并重命名。
- `lab_sccp.cpp`：稀疏条件常量传播。
- `lab_redundancy.cpp`：标量 CSE、保守访存转发、标量 LICM。

整合说明、删除清单和测试入口见 [Lab3/Lab4 说明](docs/LAB3_LAB4.md)。本次重新验证的摘要与日志在 `validation/lab34_20261205/`；再次运行产生的 IR、可执行文件和日志放在被 Git 忽略的 `evidence_lab3/`、`evidence_lab4/`。

## 保留的内容和边界

原 Lab1 的数字切分修复、Lab2 的语法错误处理和 AST 所有权处理继续保留。`return` 与括号内比较仍支持；值上下文补充逻辑运算，并适配本地 Lab3 的 `for` 和张量类型。

Lab4 已实现 CFG 清理、普通 DCE、mem2reg、SCCP、CSE、LICM。普通 DCE 不是 ADCE；没有实现函数内联、向量化、并行化等其他选做项。LICM 只使用已有的合适前置块，不外提可能陷阱的运算。

张量支持固定形状返回；无法静态推导形状的递归张量返回会报错。动态形状不匹配会 trap。已知整数除零会诊断，动态整数除零没有额外运行期保护。

本次实验输出 LLVM IR，使用 Clang 执行。Lab5 的 RISC-V/AArch64 后端沿用原仓库，尚未补齐。

## 来源

基于 [NKU-Compiler2025](https://github.com/CentaureaHO/NKU-Compiler2025) 教学框架和仓库已有 Lab1/Lab2。保留原来源注释及 [原协作记录](AI_INTERACTION.md)，本次新增代码、注释、测试与整合由 AI 辅助完成，见 [Lab3/Lab4 协作说明](AI_ASSISTANCE_LAB4.txt)。
