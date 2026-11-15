# SysY 编译实验：Lab1 词法分析与 Lab2 语法分析

项目采用 Flex、Bison 和 [NKU-Compiler2025 教学框架](https://github.com/CentaureaHO/NKU-Compiler2025)。沿用 Lab1 的词法实现和原有接口，Lab2 增加语法分析及 AST 输出，保留后续实验目录。

仓库：[GitHub](https://github.com/Tabris-Ayanami/sysy-lexer-lab) · [GitLab](https://gitlab.eduxiji.net/2414006/principle)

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

数字不支持 `u/L/f` 等类型后缀，正负号单独识别。浮点数保存为 `float`，极小数可能舍入为零。字符串不解码转义，不支持原始换行、相邻字符串拼接或字符常量。语法分析已实现；类型检查和代码生成尚未完成。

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

悬挂 else 用“已配对／未配对语句”两组规则处理，没有用优先级声明隐藏冲突。赋值仅作语句，普通表达式与条件表达式分开。完整作用域、类型检查以及代码生成属于后续实验。

## Lab1 实现思路

主要代码在 [lexer.l](frontend/parser/lexer.l)。Flex 按最长匹配选择规则，长度相同时选择靠前的规则，所以关键字写在标识符前、合法数字写在非法数字规则前。规则返回 Token 后，由 [parser.cpp](frontend/parser/parser.cpp) 转换属性，[main.cpp](main.cpp) 输出结果。

整数按进制逐位计算 `value = value * base + digit`，乘加前检查溢出；浮点数用 `strtof` 转换。多行注释使用独立的 `COMMENT` 状态。所有普通匹配都会更新位置，制表位为 4 列，CRLF 按一次换行处理。

符号表设计：用“名字 → 条目”的哈希表保存词素，平均查找复杂度 O(1)，保留字直接由词法规则识别。后续用作用域栈管理多张表，查找时由内向外搜索。本次仅保留设计，标识符属性输出名字，完整作用域符号表留在后续框架中实现。

## 验证

2026-10-26 完整构建成功，使用仓库外的验证脚本检查，词法测试 **45/45 通过**，包括 3 组框架样例，以及数字、运算符、字符串、注释、位置和错误输入。其中两项分别检查 450 个整数词素和 150 个十六进制浮点词素。框架样例和标准输出保留在 `testcase/lexer/`，可按上面的命令复验。

本次还修复了 `0x1e+2`、`0xCAFE-1` 被整体当作非法数字的问题，保证整数和相邻加减号正确分开。

2026-11-16：Lab2 通过 388 项语法检查，Lab1 词法回归通过 45 项；Bison 文法检查无冲突。验证脚本和日志保留在仓库外，官方测试输入与答案没有改动。

## AI 协作与来源

[AI 协作说明](AI_INTERACTION.md)保留 Lab1 的协作记录。Lab2 文法及对应修复为 AI 辅助实现，来源说明保留在代码注释中。项目基于 NKU-Compiler2025 教学框架继续完善，原框架代码和其中的来源注释予以保留。
