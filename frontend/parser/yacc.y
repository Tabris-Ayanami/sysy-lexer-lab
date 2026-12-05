/*
 * Lab2：在 NKU-Compiler2025 原框架中构造语法树（AI 辅助整理）。
 * 框架来源：https://github.com/CentaureaHO/NKU-Compiler2025
 * 继续使用 Lab1 的 lexer.l、token 和 Scanner；不另外实现词法分析器。
 *
 * 阅读方法：
 *   A: B C { 动作 }; 表示 B、C 匹配成功后，得到 A。
 *   $1、$2 是右侧第 1、2 项的值；$$ 是本条规则产生的结果。
 *   @1.begin.line / column 是第 1 项在源文件中的行号、列号。
 *   new 创建框架已有的节点；vector 按源码顺序保存多个孩子。
 *   例如 a + 1：左孩子是 a，右孩子是 1，父节点是 BinaryExpr(ADD)。
 *
 * 检查文法：在本文件所在目录执行 bison -d -v yacc.y。
 * 进一步检查：bison -d -v -Wall -Wcounterexamples -Werror yacc.y。
 * 本文法不使用运算符优先级声明，也不靠 %prec 掩盖悬挂 else。
 */

%skeleton "lalr1.cc"
%require "3.2"

%define api.namespace { FE }
%define api.parser.class { YaccParser }
%define api.token.constructor
%define api.value.type variant
%define parse.assert
%defines

%code requires
{
    #include <string>
    #include <frontend/ast/ast_defs.h>
    #include <frontend/ast/ast.h>
    #include <frontend/ast/stmt.h>
    #include <frontend/ast/expr.h>
    #include <frontend/ast/decl.h>
    #include <middleend/visitor/codegen/checked_codegen.h>
    #include <frontend/symbol/symbol_entry.h>

    namespace FE
    {
        class Parser;
        class Scanner;
    }
}

%code top
{
    #include <iostream>

    #include <frontend/parser/parser.h>
    #include <frontend/parser/location.hh>
    #include <frontend/parser/scanner.h>
    #include <frontend/parser/yacc.h>

    using namespace FE;
    using namespace FE::AST;

    // take 的意思是“把孩子交给新的父节点，同时把原指针清空”。
    // Bison 的 C++ 栈会销毁已经用完的符号；不清空就可能重复删除孩子。
    // template 让同一个小函数能处理表达式、语句、列表等不同指针。
    template <class T> static T* take(T*& owned)
    {
        T* result = owned;
        owned = nullptr;
        return result;
    }

    // Bison 每需要一个 token，就调用这里；实际扫描仍由 Lab1 的 Scanner 完成。
    static YaccParser::symbol_type yylex(Scanner& scanner, Parser &parser)
    {
        (void)parser;
        return scanner.nextToken(); 
    }

}

%lex-param { FE::Scanner& scanner }
%lex-param { FE::Parser& parser }
%parse-param { FE::Scanner& scanner }
%parse-param { FE::Parser& parser }

%locations

%define parse.error verbose
%define api.token.prefix {TOKEN_}

// 终结符：由 Lab1 返回，名称和数值类型全部沿用 Lab1。
// STR_CONST 等 token 保留给词法分析模式；FOR 是 Lab3 兼容扩展。
%token <int> INT_CONST
%token <long long> LL_CONST
%token <float> FLOAT_CONST
%token INT FLOAT VOID
%token TENSOR MATMUL  // 扩展关键字 tensor 及矩阵乘法 @。
%token PLUS MINUS STAR SLASH MOD ASSIGN EQ NE LT GT LE GE NOT AND OR
%token <std::string> STR_CONST ERR_TOKEN SLASH_COMMENT IDENT
%token IF ELSE FOR WHILE CONTINUE BREAK SWITCH CASE GOTO DO RETURN CONST
%token SEMICOLON COMMA LPAREN RPAREN LBRACKET RBRACKET LBRACE RBRACE
%token END

// 非终结符的值：表达式规则交回 ExprNode*，语句规则交回 StmtNode*。
// BTYPE 是基本类型；EXP 是算术表达式；COND 是 if/while 的条件。
%nterm <FE::AST::Type*> BTYPE
%nterm <FE::AST::Operator> UNARY_OP
%nterm <FE::AST::InitDecl*> INITIALIZER
%nterm <std::vector<FE::AST::InitDecl*>*> INITIALIZER_LIST
%nterm <FE::AST::VarDeclarator*> VAR_DEF CONST_DEF
%nterm <std::vector<FE::AST::VarDeclarator*>*> VAR_DEFS CONST_DEFS
%nterm <FE::AST::ParamDeclarator*> PARAM
%nterm <std::vector<FE::AST::ParamDeclarator*>*> PARAMS OPT_PARAMS
%nterm <FE::AST::ExprNode*> EXP COND LVAL PRIMARY NUMBER UNARY MUL ADD REL EQ_EXPR LAND LOR
%nterm <std::vector<FE::AST::ExprNode*>*> DIMS ARGS
%nterm <FE::AST::StmtNode*> TOP DECL FUNC_DEF BLOCK BLOCK_ITEM STMT
%nterm <FE::AST::StmtNode*> MATCHED_STMT OPEN_STMT SIMPLE_STMT FOR_INIT
%nterm <FE::AST::ExprNode*> FOR_STEP
%nterm <std::vector<FE::AST::StmtNode*>*> TOP_LIST BLOCK_ITEMS

// 解析错误时，把栈里还没交给父节点的半成品删掉。
// 普通节点直接 delete；列表要先删每个孩子，再删列表本身。
// Type* 和符号表 Entry* 由框架统一管理，不能在这里删除。
%destructor { delete $$; } <FE::AST::ExprNode*> <FE::AST::StmtNode*> <FE::AST::InitDecl*>
%destructor { delete $$; } <FE::AST::VarDeclarator*> <FE::AST::ParamDeclarator*>
%destructor { if ($$) { for (auto* p : *$$) delete p; delete $$; } }
    <std::vector<FE::AST::ExprNode*>*> <std::vector<FE::AST::StmtNode*>*>
    <std::vector<FE::AST::InitDecl*>*> <std::vector<FE::AST::VarDeclarator*>*>
    <std::vector<FE::AST::ParamDeclarator*>*>

%start PROGRAM
// 只允许零冲突；新增规则若引入冲突，Bison 必须报错。
%expect 0

%%

// 1. 整个文件：至少有一个顶层项，读到真正的文件末尾才交付整棵树。
// 顶层项只能是声明或函数，不能是普通语句；Root 最后由 main.cpp 释放。
PROGRAM:
    TOP_LIST END { parser.ast = new Root(take($1)); YYACCEPT; }
    ;
TOP_LIST:
    TOP { $$ = new std::vector<StmtNode*>{take($1)}; }
  | TOP_LIST TOP { $$ = take($1); $$->push_back(take($2)); }
    ;
TOP: DECL { $$ = take($1); } | FUNC_DEF { $$ = take($1); } ;

// 变量和形参只允许 int/float；void 单独写在函数规则里。
BTYPE:
    INT          { $$ = intType; }
  | FLOAT        { $$ = floatType; }
  | TENSOR INT   { $$ = Lab::tensorType(false); }  // 各维长度由声明或 return 决定。
  | TENSOR FLOAT { $$ = Lab::tensorType(true); }
    ;

// 2. 声明：int a,b; 和 const int a=1,b=2; 分开处理。
// const 的每一项都必须有初值，不能借用“允许无初值”的变量定义规则。
// 初值是否真为常量留给语义检查；const 的表达式必须能够在编译期求值。
DECL:
    BTYPE VAR_DEFS SEMICOLON {
        $$ = new VarDeclStmt(new VarDeclaration($1, take($2), false, @1.begin.line, @1.begin.column),
                             @1.begin.line, @1.begin.column);
    }
  | CONST BTYPE CONST_DEFS SEMICOLON {
        $$ = new VarDeclStmt(new VarDeclaration($2, take($3), true, @1.begin.line, @1.begin.column),
                             @1.begin.line, @1.begin.column);
    }
    ;
// 逗号分隔的列表：第一项创建 vector，后续项追加在末尾。
VAR_DEFS:
    VAR_DEF { $$ = new std::vector<VarDeclarator*>{take($1)}; }
  | VAR_DEFS COMMA VAR_DEF { $$ = take($1); $$->push_back(take($3)); }
    ;
CONST_DEFS:
    CONST_DEF { $$ = new std::vector<VarDeclarator*>{take($1)}; }
  | CONST_DEFS COMMA CONST_DEF { $$ = take($1); $$->push_back(take($3)); }
    ;
VAR_DEF:
    LVAL { $$ = new VarDeclarator(take($1), nullptr, @1.begin.line, @1.begin.column); }
  | LVAL ASSIGN INITIALIZER { $$ = new VarDeclarator(take($1), take($3), @1.begin.line, @1.begin.column); }
    ;
CONST_DEF:
    LVAL ASSIGN INITIALIZER { $$ = new VarDeclarator(take($1), take($3), @1.begin.line, @1.begin.column); }
    ;
// 初值既可以是一个表达式，也可以是嵌套花括号列表；{} 也是合法初值。
INITIALIZER:
    EXP { $$ = new Initializer(take($1), @1.begin.line, @1.begin.column); }
  | LBRACE RBRACE {
        $$ = new InitializerList(new std::vector<InitDecl*>(), @1.begin.line, @1.begin.column);
    }
  | LBRACE INITIALIZER_LIST RBRACE { $$ = new InitializerList(take($2), @1.begin.line, @1.begin.column); }
    ;
INITIALIZER_LIST:
    INITIALIZER { $$ = new std::vector<InitDecl*>{take($1)}; }
  | INITIALIZER_LIST COMMA INITIALIZER { $$ = take($1); $$->push_back(take($3)); }
    ;

// 3. 函数：返回类型、名字、形参列表、函数体，分别放进框架的 FuncDeclStmt。
FUNC_DEF:
    BTYPE IDENT LPAREN OPT_PARAMS RPAREN BLOCK {
        $$ = new FuncDeclStmt($1, Entry::getEntry($2), take($4), take($6), @1.begin.line, @1.begin.column);
    }
  | VOID IDENT LPAREN OPT_PARAMS RPAREN BLOCK {
        $$ = new FuncDeclStmt(voidType, Entry::getEntry($2), take($4), take($6), @1.begin.line, @1.begin.column);
    }
    ;
// 空参数表也创建一个空 vector；因此 f() 和 f(int x) 使用相同的节点接口。
OPT_PARAMS:
    %empty { $$ = new std::vector<ParamDeclarator*>(); }
  | PARAMS { $$ = take($1); }
    ;
PARAMS:
    PARAM { $$ = new std::vector<ParamDeclarator*>{take($1)}; }
  | PARAMS COMMA PARAM { $$ = take($1); $$->push_back(take($3)); }
    ;
// 数组形参第一维可以省略，例如 int a[][3]；框架用字面量 -1 表示空的 []。
PARAM:
    BTYPE IDENT { $$ = new ParamDeclarator($1, Entry::getEntry($2), nullptr, @1.begin.line, @1.begin.column); }
  | BTYPE IDENT LBRACKET RBRACKET {
        auto* dims = new std::vector<ExprNode*>{new LiteralExpr(-1, @3.begin.line, @3.begin.column)};
        $$ = new ParamDeclarator($1, Entry::getEntry($2), dims, @1.begin.line, @1.begin.column);
    }
  | BTYPE IDENT LBRACKET RBRACKET DIMS {
        $5->insert($5->begin(), new LiteralExpr(-1, @3.begin.line, @3.begin.column));
        $$ = new ParamDeclarator($1, Entry::getEntry($2), take($5), @1.begin.line, @1.begin.column);
    }
  // 框架的 witharray.sy 还使用 int a[10]，这里保留这条兼容规则。
  | BTYPE IDENT DIMS {
        $$ = new ParamDeclarator($1, Entry::getEntry($2), take($3), @1.begin.line, @1.begin.column);
    }
    ;
// 4. 花括号块：允许空块，也允许声明与语句混合出现。
BLOCK:
    LBRACE BLOCK_ITEMS RBRACE { $$ = new BlockStmt(take($2), @1.begin.line, @1.begin.column); }
    ;
BLOCK_ITEMS:
    %empty { $$ = new std::vector<StmtNode*>(); }
  | BLOCK_ITEMS BLOCK_ITEM { $$ = take($1); $$->push_back(take($2)); }
    ;
BLOCK_ITEM: DECL { $$ = take($1); } | STMT { $$ = take($1); } ;

// 5. 消除悬挂 else：把语句明确分成“已配对”和“仍有 if 等待 else”。
// MATCHED_STMT：外面不能再接 else，例如普通语句、块、完整的 if-else。
// OPEN_STMT：末尾还有一个没有 else 的 if，可以继续接 else。
// if-else 的 then 必须已经配对，所以 else 只能先配最近的那个 if。
// while 的循环体也可能是未配对的 if，必须把这种情况继续归入 OPEN_STMT。
// 例如 if(a) while(b) if(c) x=1; else x=2;，else 应归内层 if(c)。
STMT:
    MATCHED_STMT { $$ = take($1); }
  | OPEN_STMT { $$ = take($1); }
    ;
MATCHED_STMT:
    SIMPLE_STMT { $$ = take($1); }
  | IF LPAREN COND RPAREN MATCHED_STMT ELSE MATCHED_STMT {
        $$ = new IfStmt(take($3), take($5), take($7), @1.begin.line, @1.begin.column);
    }
  | WHILE LPAREN COND RPAREN MATCHED_STMT {
        $$ = new WhileStmt(take($3), take($5), @1.begin.line, @1.begin.column);
    }
  // for 与 while 使用相同的已配对/未配对分类，保证 else 仍匹配最近的 if。
  | FOR LPAREN FOR_INIT COND SEMICOLON FOR_STEP RPAREN MATCHED_STMT {
        $$ = new ForStmt(take($3), take($4), take($6), take($8), @1.begin.line, @1.begin.column);
    }
    ;
OPEN_STMT:
    IF LPAREN COND RPAREN STMT {
        $$ = new IfStmt(take($3), take($5), nullptr, @1.begin.line, @1.begin.column);
    }
  | IF LPAREN COND RPAREN MATCHED_STMT ELSE OPEN_STMT {
        $$ = new IfStmt(take($3), take($5), take($7), @1.begin.line, @1.begin.column);
    }
  | WHILE LPAREN COND RPAREN OPEN_STMT {
        $$ = new WhileStmt(take($3), take($5), @1.begin.line, @1.begin.column);
    }
  // for 与 while 使用相同的已配对/未配对分类，保证 else 仍匹配最近的 if。
  | FOR LPAREN FOR_INIT COND SEMICOLON FOR_STEP RPAREN OPEN_STMT {
        $$ = new ForStmt(take($3), take($4), take($6), take($8), @1.begin.line, @1.begin.column);
    }
    ;

// for 的初始化可以声明变量，也可以执行一次赋值；分号由 FOR_INIT 消耗。
// 步进赋值只在这里作为表达式节点保存，普通赋值仍然只能作为语句使用。
FOR_INIT:
    DECL { $$ = take($1); }
  | FOR_STEP SEMICOLON { $$ = new ExprStmt(take($1), @1.begin.line, @1.begin.column); }
    ;
FOR_STEP:
    LVAL ASSIGN EXP { $$ = new BinaryExpr(Operator::ASSIGN, take($1), take($3), @1.begin.line, @1.begin.column); }
  | EXP { $$ = take($1); }
    ;

// 普通语句不含裸露的 if/while；花括号内的 if 已被块边界隔开。
// 声明不是语句，所以 if(a) int b; 不合法，写成 if(a) { int b; } 才合法。
// 赋值也是语句，不是可返回的表达式；return a=1; 和 a=b=1; 都不合法。
SIMPLE_STMT:
    LVAL ASSIGN EXP SEMICOLON {
        $$ = new ExprStmt(new BinaryExpr(Operator::ASSIGN, take($1), take($3), @1.begin.line, @1.begin.column),
                          @1.begin.line, @1.begin.column);
    }
  | EXP SEMICOLON { $$ = new ExprStmt(take($1), @1.begin.line, @1.begin.column); }
  | SEMICOLON { $$ = new ExprStmt(nullptr, @1.begin.line, @1.begin.column); }
  | BLOCK { $$ = take($1); }
  | BREAK SEMICOLON { $$ = new BreakStmt(@1.begin.line, @1.begin.column); }
  | CONTINUE SEMICOLON { $$ = new ContinueStmt(@1.begin.line, @1.begin.column); }
  | RETURN SEMICOLON { $$ = new ReturnStmt(nullptr, @1.begin.line, @1.begin.column); }
  // COND 包含算术、比较和逻辑运算，例如 return a < b && b < c;。
  | RETURN COND SEMICOLON { $$ = new ReturnStmt(take($2), @1.begin.line, @1.begin.column); }
    ;

// 6. 表达式：EXP 和 COND 均允许算术、比较与逻辑运算，优先级保持不变。
// 优先级由这些层级自然决定，不用 %left / %right 另外指定。
// Lab3：值上下文也允许比较/逻辑运算；CheckedCodeGen 将 bool 转成目标类型。
EXP: LOR { $$ = take($1); } ;
COND: LOR { $$ = take($1); } ;
// 从下往上：基本项 → 一元 → 乘除模 → 加减 → 关系 → 相等 → && → ||。
// 同级使用左递归，所以 a-b-c 得到 (a-b)-c；一元递归则从右向左结合。
// 例如 a+b*c：先由 MUL 构造 b*c，再由 ADD 把 a 和乘法节点连接起来。
LOR:
    LAND { $$ = take($1); }
  | LOR OR LAND { $$ = new BinaryExpr(Operator::OR, take($1), take($3), @1.begin.line, @1.begin.column); }
    ;
LAND:
    EQ_EXPR { $$ = take($1); }
  | LAND AND EQ_EXPR { $$ = new BinaryExpr(Operator::AND, take($1), take($3), @1.begin.line, @1.begin.column); }
    ;
EQ_EXPR:
    REL { $$ = take($1); }
  | EQ_EXPR EQ REL { $$ = new BinaryExpr(Operator::EQ, take($1), take($3), @1.begin.line, @1.begin.column); }
  | EQ_EXPR NE REL { $$ = new BinaryExpr(Operator::NEQ, take($1), take($3), @1.begin.line, @1.begin.column); }
    ;
REL:
    ADD { $$ = take($1); }
  | REL LT ADD { $$ = new BinaryExpr(Operator::LT, take($1), take($3), @1.begin.line, @1.begin.column); }
  | REL LE ADD { $$ = new BinaryExpr(Operator::LE, take($1), take($3), @1.begin.line, @1.begin.column); }
  | REL GT ADD { $$ = new BinaryExpr(Operator::GT, take($1), take($3), @1.begin.line, @1.begin.column); }
  | REL GE ADD { $$ = new BinaryExpr(Operator::GE, take($1), take($3), @1.begin.line, @1.begin.column); }
    ;
ADD:
    MUL { $$ = take($1); }
  | ADD PLUS MUL { $$ = new BinaryExpr(Operator::ADD, take($1), take($3), @1.begin.line, @1.begin.column); }
  | ADD MINUS MUL { $$ = new BinaryExpr(Operator::SUB, take($1), take($3), @1.begin.line, @1.begin.column); }
    ;
MUL:
    UNARY { $$ = take($1); }
  | MUL STAR UNARY { $$ = new BinaryExpr(Operator::MUL, take($1), take($3), @1.begin.line, @1.begin.column); }
  | MUL SLASH UNARY { $$ = new BinaryExpr(Operator::DIV, take($1), take($3), @1.begin.line, @1.begin.column); }
  | MUL MOD UNARY { $$ = new BinaryExpr(Operator::MOD, take($1), take($3), @1.begin.line, @1.begin.column); }
  | MUL MATMUL UNARY { $$ = new BinaryExpr(Operator::MATMUL, take($1), take($3), @1.begin.line, @1.begin.column); }
    ;
// 一元运算的节点位置取运算符；函数调用也属于这一层。
UNARY:
    PRIMARY { $$ = take($1); }
  | UNARY_OP UNARY { $$ = new UnaryExpr($1, take($2), @1.begin.line, @1.begin.column); }
  | IDENT LPAREN RPAREN {
        if ($1 == "starttime" || $1 == "stoptime") {
            // 原框架的计时库约定：无参 starttime/stoptime 要改名并补上源码行号。
            auto* args = new std::vector<ExprNode*>{new LiteralExpr(@1.begin.line, @1.begin.line, @1.begin.column)};
            $$ = new CallExpr(Entry::getEntry("_sysy_" + $1), args, @1.begin.line, @1.begin.column);
        } else {
            $$ = new CallExpr(Entry::getEntry($1), nullptr, @1.begin.line, @1.begin.column);
        }
    }
  | IDENT LPAREN ARGS RPAREN { $$ = new CallExpr(Entry::getEntry($1), take($3), @1.begin.line, @1.begin.column); }
    ;
UNARY_OP:
    PLUS { $$ = Operator::ADD; }
  | MINUS { $$ = Operator::SUB; }
  | NOT { $$ = Operator::NOT; }
    ;
// 括号内可以写完整条件，例如 !(a > b)。直接沿用括号内的子树。
PRIMARY:
    NUMBER { $$ = take($1); }
  | LVAL { $$ = take($1); }
  | LPAREN COND RPAREN { $$ = take($2); }
    ;
// 数值直接使用 Lab1 扫描好的值；LL_CONST 用于暂存 2147483648 等较大的正数。
NUMBER:
    INT_CONST { $$ = new LiteralExpr($1, @1.begin.line, @1.begin.column); }
  | LL_CONST { $$ = new LiteralExpr($1, @1.begin.line, @1.begin.column); }
  | FLOAT_CONST { $$ = new LiteralExpr($1, @1.begin.line, @1.begin.column); }
    ;
// 实参列表的逗号只是分隔符，不是 C 语言的逗号表达式。
ARGS:
    EXP { $$ = new std::vector<ExprNode*>{take($1)}; }
  | ARGS COMMA EXP { $$ = take($1); $$->push_back(take($3)); }
    ;
// 7. 左值：变量名，或者带一个/多个下标的数组元素。
// Entry::getEntry 保留框架的符号表入口；完整作用域检查属于后续实验。
LVAL:
    IDENT { $$ = new LeftValExpr(Entry::getEntry($1), nullptr, @1.begin.line, @1.begin.column); }
  | IDENT DIMS { $$ = new LeftValExpr(Entry::getEntry($1), take($2), @1.begin.line, @1.begin.column); }
    ;
// 每遇到一对 [表达式]，就追加一维；声明维度和访问下标都保持原来的顺序。
DIMS:
    LBRACKET EXP RBRACKET { $$ = new std::vector<ExprNode*>{take($2)}; }
  | DIMS LBRACKET EXP RBRACKET { $$ = take($1); $$->push_back(take($3)); }
    ;

%%
// 统一交给框架输出 Bison 的错误原因及源码位置。
void FE::YaccParser::error(const FE::location& location, const std::string& message)
{
    std::cerr << "msg: " << message << ", error happened at: " << location << std::endl;
}
