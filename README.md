# SysY 词法分析实验

本次实验采用 Flex 和 [NKU-Compiler2025 教学框架](https://github.com/CentaureaHO/NKU-Compiler2025)，将源程序转换为单词流，输出单词类别、词素、属性及行列位置。我们选用完整框架，保留后续实验的目录，本次只实现词法分析。

仓库：[GitHub](https://github.com/Tabris-Ayanami/sysy-lexer-lab) · [GitLab](https://gitlab.eduxiji.net/2414006/principle)

## 实现功能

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

数字不支持 `u/L/f` 等类型后缀，正负号单独识别。浮点数保存为 `float`，极小数可能舍入为零。字符串不解码转义，不支持原始换行、相邻字符串拼接或字符常量。语法分析、类型检查和代码生成尚未完成。

## 运行方法

环境：Ubuntu / WSL。依赖：`build-essential`、`flex`、`bison`、`clang-format`、`python3`。使用用户目录安装的 clang-format 时，需要将 `~/.local/bin` 加入 PATH。

```sh
make
./bin/compiler -lexer -o sample.out testcase/lexer/simple.sy
cat sample.out
diff -u testcase/lexer/simple.lexer sample.out
```

输入 `int a = 1;`，依次得到 `INT`、`IDENT`、`ASSIGN`、`INT_CONST`、`SEMICOLON`。输出为 `Token / Lexeme / Property / Line / Column` 五列，行从 1 开始，列从 0 开始。

框架的 Lab2 文法尚未补全，构建时仍有 Bison 警告；本次验证的是 `-lexer` 模式。

## 实现思路

主要代码在 [lexer.l](frontend/parser/lexer.l)。Flex 按最长匹配选择规则，长度相同时选择靠前的规则，所以关键字写在标识符前、合法数字写在非法数字规则前。规则返回 Token 后，由 [parser.cpp](frontend/parser/parser.cpp) 转换属性，[main.cpp](main.cpp) 输出结果。

整数按进制逐位计算 `value = value * base + digit`，乘加前检查溢出；浮点数用 `strtof` 转换。多行注释使用独立的 `COMMENT` 状态。所有普通匹配都会更新位置，制表位为 4 列，CRLF 按一次换行处理。

符号表设计：用“名字 → 条目”的哈希表保存词素，平均查找复杂度 O(1)，保留字直接由词法规则识别。后续用作用域栈管理多张表，查找时由内向外搜索。本次仅保留设计，标识符属性输出名字，完整作用域符号表留在后续框架中实现。

## 测试

2026-10-26 完整构建成功，使用仓库外的验证脚本检查，词法测试 **45/45 通过**，包括 3 组框架样例，以及数字、运算符、字符串、注释、位置和错误输入。其中两项分别检查 450 个整数词素和 150 个十六进制浮点词素。框架样例和标准输出保留在 `testcase/lexer/`，可按上面的命令复验。

本次还修复了 `0x1e+2`、`0xCAFE-1` 被整体当作非法数字的问题，保证整数和相邻加减号正确分开。

## AI 协作与来源

[AI 协作说明](AI_INTERACTION.md)记录分工与协作过程，完整原始聊天需另附。项目基于 NKU-Compiler2025 教学框架及小组提供的词法版本继续完善，原框架代码和其中的来源注释予以保留。
