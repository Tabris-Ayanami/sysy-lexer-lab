%{
// AI-assisted Lab1. Based on the NKU-Compiler2025 lexer.l scaffold.
// Attribution and limitations: AI_INTERACTION.md.
#include <frontend/parser/yacc.h>
#include <frontend/parser/scanner.h>
#include <frontend/parser/parser.h>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
using namespace FE;
#define YY_USER_ACTION advance(yytext, yyleng);
#define RETT(x) return YaccParser::make_##x(loc);
static long long parseInteger(const char* text);
static float parseFloat(const char* text);
%}

%option c++ noyywrap nodefault
%option yyclass="Scanner"
%option prefix="Yacc_"
%x COMMENT

D       [0-9]
H       [0-9a-fA-F]
E       [eE][+-]?{D}+
P       [pP][+-]?{D}+
DECFLT  (({D}+\.{D}*|\.{D}+)({E})?|{D}+{E})
HEXFLT  0[xX]({H}+\.{H}*|\.{H}+|{H}+){P}
INTEGER (0[xX]{H}+|0[0-7]*|[1-9]{D}*)
ID      [A-Za-z_][A-Za-z_0-9]*

%%

[ \t\r\n\f\v]+       { /* Shared position tracking applies to every rule. */ }
"//"[^\r\n]*        { /* No token. */ }
"/*"                { commentStart = loc; BEGIN(COMMENT); }
<COMMENT>"*/"       { BEGIN(INITIAL); }
<COMMENT>[^*]+      { /* May contain newlines and tabs. */ }
<COMMENT>"*"        { /* Non-nested: first closing delimiter terminates. */ }
<COMMENT><<EOF>>    {
    loc = commentStart;
    BEGIN(INITIAL);
    _parser.reportError(loc, "unterminated block comment");
    return YaccParser::make_ERR_TOKEN("unterminated block comment", loc);
}

"const"             { RETT(CONST) }
"int"               { RETT(INT) }
"float"             { RETT(FLOAT) }
"tensor"            { RETT(TENSOR) }  // 张量扩展的关键字。
"void"              { RETT(VOID) }
"if"                { RETT(IF) }
"else"              { RETT(ELSE) }
"while"             { RETT(WHILE) }
"break"             { RETT(BREAK) }
"continue"          { RETT(CONTINUE) }
"return"            { RETT(RETURN) }
"for"               { RETT(FOR) }
"switch"            { RETT(SWITCH) }
"case"              { RETT(CASE) }
"goto"              { RETT(GOTO) }
"do"                { RETT(DO) }

{DECFLT}|{HEXFLT}   {
    try { return YaccParser::make_FLOAT_CONST(parseFloat(yytext), loc); }
    catch (const std::exception& e) {
        _parser.reportError(loc, e.what());
        return YaccParser::make_ERR_TOKEN(std::string(yytext, yyleng), loc);
    }
}
{INTEGER}           {
    try {
        const long long value = parseInteger(yytext);
        if (value > std::numeric_limits<int>::max())
            return YaccParser::make_LL_CONST(value, loc);
        return YaccParser::make_INT_CONST(static_cast<int>(value), loc);
    } catch (const std::exception& e) {
        _parser.reportError(loc, e.what());
        return YaccParser::make_ERR_TOKEN(std::string(yytext, yyleng), loc);
    }
}
    /* AI-assisted fix: hexadecimal exponents use p/P, so 0x1e+2 must keep its plus token. */
0[xX]([A-Za-z_0-9.]|[pP][+-])* {
    _parser.reportError(loc, "invalid numeric literal (suffixes are not supported)");
    return YaccParser::make_ERR_TOKEN(std::string(yytext, yyleng), loc);
}
({D}+(\.{D}*)?|\.{D}+)([eE][+-]?)?[A-Za-z_0-9.]* {
    _parser.reportError(loc, "invalid numeric literal (suffixes are not supported)");
    return YaccParser::make_ERR_TOKEN(std::string(yytext, yyleng), loc);
}
{ID}                { return YaccParser::make_IDENT(std::string(yytext, yyleng), loc); }
\"([^\"\\\r\n]|\\[^\r\n])*\" {
    // Preserve escape spelling, as in the framework string convention.
    return YaccParser::make_STR_CONST(std::string(yytext + 1, yyleng - 2), loc);
}
\"([^\"\\\r\n]|\\[^\r\n])*\\? {
    _parser.reportError(loc, "unterminated string literal");
    return YaccParser::make_ERR_TOKEN(std::string(yytext, yyleng), loc);
}

"+"                 { RETT(PLUS) }
"-"                 { RETT(MINUS) }
"*"                 { RETT(STAR) }
"@"                 { RETT(MATMUL) }  // 和逐元素乘法 * 使用不同的 token。
"/"                 { RETT(SLASH) }
"%"                 { RETT(MOD) }
"=="                { RETT(EQ) }
"!="                { RETT(NE) }
"<="                { RETT(LE) }
">="                { RETT(GE) }
"<"                 { RETT(LT) }
">"                 { RETT(GT) }
"="                 { RETT(ASSIGN) }
"!"                 { RETT(NOT) }
"&&"                { RETT(AND) }
"||"                { RETT(OR) }
";"                 { RETT(SEMICOLON) }
","                 { RETT(COMMA) }
"("                 { RETT(LPAREN) }
")"                 { RETT(RPAREN) }
"["                 { RETT(LBRACKET) }
"]"                 { RETT(RBRACKET) }
"{"                 { RETT(LBRACE) }
"}"                 { RETT(RBRACE) }
.                   {
    _parser.reportError(loc, "unrecognized character");
    return YaccParser::make_ERR_TOKEN(std::string(yytext, yyleng), loc);
}
<<EOF>>             { loc.step(); RETT(END) }

%%

void FE::Scanner::advance(const char* text, int length)
{
    loc.step();
    for (int i = 0; i < length; ++i) {
        const char c = text[i];
        if (c == '\r') loc.lines(1);
        else if (c == '\n') { if (!previousCR) loc.lines(1); }
        else if (c == '\t') loc.columns(4 - ((loc.end.column - 1) % 4));
        else loc.columns(1);
        previousCR = c == '\r';
    }
}

static long long parseInteger(const char* text)
{
    int base = 10;
    const char* p = text;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { base = 16; p += 2; }
    else if (p[0] == '0') base = 8;
    long long value = 0;
    for (; *p; ++p) {
        const int digit = *p <= '9' ? *p - '0' : (*p <= 'F' ? *p - 'A' + 10 : *p - 'a' + 10);
        // Check BEFORE multiply/add: signed overflow is undefined behavior.
        if (value > (std::numeric_limits<long long>::max() - digit) / base)
            throw std::out_of_range("integer literal exceeds signed 64-bit range");
        value = value * base + digit;
    }
    return value;
}

static float parseFloat(const char* text)
{
    char* end = nullptr;
    const float value = std::strtof(text, &end);
    if (!end || *end) throw std::invalid_argument("invalid floating literal");
    if (!std::isfinite(value)) throw std::out_of_range("floating literal overflow");
    // Finite subnormal values and underflow rounded to zero are accepted.
    return value;
}
