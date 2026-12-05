# Lab3 / Lab4 整合说明

以远程 `af0fdfa6b1dc7aca5212561a8de4c9b38dfde61a` 为基线，将本地 `compiler_optimization_20261205` 的 Lab3/Lab4 实现接入仓库。提交追加在原历史之后，旧版本可由 Git 历史恢复。

## 替换范围

语义检查、作用域、IR 和张量生成统一由 `CheckedCodeGen` 负责。原来在主程序中串联的 `ASTChecker` 和 `ASTCodeGen` 已移除，避免两套规则并存。删除的文件：

```
frontend/ast/visitor/sementic_check/ast_checker.h
frontend/ast/visitor/sementic_check/ast_checker.cpp
frontend/ast/visitor/sementic_check/decl_checker.cpp
frontend/ast/visitor/sementic_check/expr_checker.cpp
frontend/ast/visitor/sementic_check/stmt_checker.cpp
frontend/ast/visitor/sementic_check/type_infer.cpp
frontend/symbol/symbol_table.h
frontend/symbol/symbol_table.cpp
middleend/visitor/codegen/ast_codegen.h
middleend/visitor/codegen/ast_codegen.cpp
middleend/visitor/codegen/decl_codegen.cpp
middleend/visitor/codegen/expr_codegen.cpp
middleend/visitor/codegen/stmt_codegen.cpp
middleend/visitor/codegen/type_convert.cpp
middleend/visitor/codegen/tensor_codegen.cpp
```

作用域由 `CheckedCodeGen::scopes` 保存，从内向外查找；只检查当前层重定义。AST、IR 基础结构与打印器采用本地实现所需版本。原 `-semant` 命令仍可使用，但成功输出普通 AST，不再附加旧版检查器生成的类型注记。

保留远程的词法修复、解析错误清理、无冲突文法和指针所有权处理。张量类型改接 `Lab::tensorType`，语法兼容本地 `for` 与值上下文中的逻辑表达式。优化使用原框架的 `ME::FunctionPass` 接口，入口为 `Lab::optimize`。

`backend/`、`testcase/`、教师 `test.py` 和 `optimize_test.py` 保持远程原内容。原同学的演示用例与协作记录也保留，历史作者信息不变。

## 如何读新增代码

先看 `main.cpp`：解析 AST 后，创建 `ME::Module`，调用 `CheckedCodeGen::run`。检查失败抛出带行号的异常，主程序以非零状态退出，不打印半成品 IR。

再看 `checked_values.cpp` 和 `checked_flow.cpp`：变量有类型、形状、地址和 const 标记。标量使用 load/store；条件与循环分成基本块，以分支指令连接。逻辑与/或通过控制流实现短路，只执行需要的右操作数。

张量把多维数据按行存放。逐元素运算展开为循环，标量广播只计算标量一次，矩阵乘法按行列累加。返回张量时由调用者提供缓冲区，避免返回函数局部数组地址。

Lab4 先清理 CFG，再用支配树和支配边界插入 phi，把局部标量的访存转为 SSA。SCCP 只沿可执行边传播常量；CSE 在支配关系保证下复用相同计算；LICM 将安全的循环不变量移到已有前置块。每次改图后重建需要的分析信息。

## 复验

```bash
make -j4
python3 run_regression.py --suite functional
python3 run_regression.py --suite optimize
python3 run_regression.py --suite custom
python3 run_regression.py --suite semant
python3 run_demo.py
python3 tools/run_teacher_checks.py
```

合法程序分别使用 O0/O1，先 `llvm-as` 检查，再以 `clang -O0` 链接执行，同时比较输出和退出码。语义负例必须以预期的语义诊断退出，崩溃不计为通过。

`tools/run_teacher_checks.py` 在临时目录把教师脚本中的 `clang-15` 名称映射到已安装的 Clang；不修改教师脚本。优化发生在本项目编译器内部，链接时没有使用 Clang 优化来代替自研优化。

新增的 `tests_lab4/provided_tensor/111_tensor_comprehensive.sy` 和 `.out` 是用户提供的一组综合张量测试，保持原始内容。
