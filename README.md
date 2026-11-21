# SysY 编译实验：类型检查与中间代码生成

本次实验以 GitLab 的 `62c1351` 为基线，在已有 Flex、Bison 和 [NKU-Compiler2025 教学框架](https://github.com/CentaureaHO/NKU-Compiler2025) 的 AST 上实现类型检查和 LLVM IR 生成。张量扩展按课程的《张量实现要求》实现。

仓库：[GitHub](https://github.com/Tabris-Ayanami/sysy-lexer-lab) · [GitLab](https://gitlab.eduxiji.net/2414006/principle)

## 本次实验怎么运行

在 Ubuntu 或 WSL 中进入本工程目录。

```sh
make -j8
./bin/compiler -semant -o /tmp/lab3.ast.txt local_tests/lab3_demo.sy
./bin/compiler -llvm -O0 -o /tmp/lab3.ll local_tests/lab3_demo.sy
clang /tmp/lab3.ll lib/libsysy_x86.a -o /tmp/lab3-demo
/tmp/lab3-demo
```

LLVM 14 需要给 `clang` 加 `-mllvm -opaque-pointers`，给 `llvm-as` 加 `-opaque-pointers`。例程应依次输出 `8`、`58 154`、`7`。用 `./bin/compiler -semant local_tests/lab3_type_error.sy` 可以看到一条矩阵形状错误及所在节点。原来的 `-parser` 仍然打印未经语义检查的树。

## 从哪里读代码

1. [symbol_table.cpp](frontend/symbol/symbol_table.cpp) 每进入一层花括号就压入一张符号表，查找时从里往外找。再读 [expr_checker.cpp](frontend/ast/visitor/sementic_check/expr_checker.cpp)，看语义检查如何先访问左右子树，再为父节点确定类型。
2. [stmt_codegen.cpp](middleend/visitor/codegen/stmt_codegen.cpp) 用条件块、循环体和结束块翻译 `while`。`break` 跳到结束块，`continue` 跳回条件块。两个目标保存在栈中，嵌套循环各用各的目标。
3. [tensor_codegen.cpp](middleend/visitor/codegen/tensor_codegen.cpp) 把多维张量按行存放，逐元素运算使用一个循环，`@` 为每个输出元素累加一行与一列的乘积。`[]` 形参由调用者同时传入数据地址和首维长度。张量返回值写到调用者预先分配的缓冲区。

## Lab1：词法功能

| 类别 | 支持内容 |
| --- | --- |
| 类型关键字 | `int`、`float`、`void` |
| 整数 | `0`、十进制 `123`、八进制 `012`、十六进制 `0xA` / `0Xff` |
| 大整数 | 超过 `int` 正数范围时返回 `LL_CONST`，最大值为 `9223372036854775807`；再大则报错 |
| 十进制浮点数 | 普通小数 `3.14`、缺整数部分 `.5`、缺小数部分 `5.`、科学计数法 `1e2` / `1.e-2` |
| 十六进制浮点数 | 带 `p/P` 指数，如 `0x1p5`、`0X1.8P+1`、`0x.AP-3` |
| 算术运算符 | `+ - * / %` |
| 赋值与比较 | `=`、`< > <= >= == !=` |
| 逻辑运算符 | `!`、`&&`、`\|\|` |
| 注释 | `//` 单行注释；`/*` 到第一次出现的 `*/`，不支持嵌套 |
| 标识符与其他关键字 | 标识符以字母或下划线开头；支持 `const if else while break continue return`，保留框架的 `for switch case goto do` |
| 分隔符 | `; , ( ) [ ] { }` |
| 字符串 | 识别双引号字符串，属性去掉外层引号，保留 `\n`、`\"` 等转义原文 |
| 错误处理 | 非法字符、非法数字、溢出、未闭合注释或字符串等返回 `ERR_TOKEN`，程序以非零状态退出 |

数字不支持 `u/L/f` 等类型后缀，正负号单独识别。浮点数保存为 `float`，极小数可能舍入为零。字符串不解码转义，不支持原始换行、相邻字符串拼接或字符常量。本次补充了 `tensor` 关键字和 `@` 运算符。

## 运行方法

环境：Ubuntu / WSL。依赖：C++17 编译器、GNU make 4.3+、Flex、Bison 3.2+；clang-format 可选。

```sh
make
./bin/compiler -lexer -o sample.out testcase/lexer/simple.sy
cat sample.out
diff -u testcase/lexer/simple.lexer sample.out
```

输入 `int a = 1;`，依次得到 `INT`、`IDENT`、`ASSIGN`、`INT_CONST`、`SEMICOLON`。输出为 `Token / Lexeme / Property / Line / Column` 五列，行从 1 开始，列从 0 开始。

## Lab2：语法分析与 AST

文法在 [yacc.y](frontend/parser/yacc.y)，每组规则旁有中文说明。支持 int/float、常量和变量、多维数组、函数、条件、循环和返回语句。继续使用框架的 AST 节点和符号表接口。

```sh
./bin/compiler -parser -o tree.txt local_tests/lab2_demo.sy
cat tree.txt
# 检查文法；正常情况下没有移进/归约或归约/归约冲突。
cd frontend/parser
bison -d -v -Wall -Wcounterexamples -Werror yacc.y
```

悬挂 else 用“已配对／未配对语句”两组规则处理。赋值仅作语句，普通表达式与条件表达式分开。

## Lab1 实现思路

主要代码在 [lexer.l](frontend/parser/lexer.l)。Flex 按最长匹配选择规则，长度相同时选择靠前的规则，所以关键字写在标识符前、合法数字写在非法数字规则前。规则返回 Token 后，由 [parser.cpp](frontend/parser/parser.cpp) 转换属性，[main.cpp](main.cpp) 输出结果。

整数按进制逐位计算 `value = value * base + digit`，乘加前检查溢出；浮点数用 `strtof` 转换。多行注释使用独立的 `COMMENT` 状态。所有普通匹配都会更新位置，制表位为 4 列，CRLF 按一次换行处理。

符号表设计：用“名字 → 条目”的哈希表保存词素，平均查找复杂度 O(1)，保留字直接由词法规则识别。后续用作用域栈管理多张表，查找时由内向外搜索。本次仅保留设计，标识符属性输出名字，完整作用域符号表留在后续框架中实现。

## 验证

本次从零构建成功。框架 `test.py --stage llvm --opt 0` 的 Basic 和 Advanced 各通过 100 项，`testcase/semant` 的 18 项均报告了预期的语义错误。张量自测覆盖整数逐元素运算、浮点矩阵乘法、形参首维、固定形状返回和错误形状。课程例程在 `-O0` 与 `-O1` 下均得到相同输出。

2026-10-26 完整构建成功，使用仓库外的验证脚本检查，词法测试 **45/45 通过**，包括 3 组框架样例，以及数字、运算符、字符串、注释、位置和错误输入。其中两项分别检查 450 个整数词素和 150 个十六进制浮点词素。框架样例和标准输出保留在 `testcase/lexer/`，可按上面的命令复验。

本次还修复了 `0x1e+2`、`0xCAFE-1` 被整体当作非法数字的问题，保证整数和相邻加减号正确分开。

2026-11-16：Lab2 通过 388 项语法检查，Lab1 词法回归通过 45 项；Bison 文法检查无冲突。验证脚本和日志保留在仓库外，官方测试输入与答案没有改动。

## AI 协作与来源

[AI 协作说明](AI_INTERACTION.md)保留 Lab1 的协作记录。Lab2 文法及对应修复为 AI 辅助实现，来源说明保留在代码注释中。项目基于 NKU-Compiler2025 教学框架继续完善，原框架代码和其中的来源注释予以保留。
