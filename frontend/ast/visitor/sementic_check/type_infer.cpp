#include <frontend/ast/visitor/sementic_check/ast_checker.h>

namespace FE::AST
{
    ExprValue ASTChecker::typeInfer(const ExprValue& operand, Operator op, const Node&, bool&)
    {
        Type* type = operand.value.type == floatType ? floatType : intType;
        ExprValue result;
        result.value.type = op == Operator::NOT ? boolType : type;
        result.isConstexpr = operand.isConstexpr;
        if (!result.isConstexpr) return result;

        // int 用较宽的临时值做取负，避免在 C++ 中对 INT_MIN 取负。
        if (op == Operator::NOT) result.value = VarValue(!operand.getBool());
        else if (op == Operator::ADD) result.value = convertConstant(type, operand.value);
        else if (type == floatType) result.value = VarValue(-operand.getFloat());
        else result.value = VarValue(static_cast<int>(-static_cast<long long>(operand.getInt())));
        return result;
    }

    ExprValue ASTChecker::typeInfer(const ExprValue& lhs, const ExprValue& rhs, Operator op,
        const Node&, bool& hasError)
    {
        bool floating = lhs.value.type == floatType || rhs.value.type == floatType;
        bool compare = op == Operator::GT || op == Operator::GE || op == Operator::LT ||
            op == Operator::LE || op == Operator::EQ || op == Operator::NEQ;
        bool logical = op == Operator::AND || op == Operator::OR;
        ExprValue result;
        result.value.type = compare || logical ? boolType : (floating ? floatType : intType);
        result.isConstexpr = lhs.isConstexpr && rhs.isConstexpr;

        if (logical && lhs.isConstexpr && (lhs.getBool() == (op == Operator::OR)))
        {
            // 左侧已经决定整个结果，右侧即使不是常量也不会执行。
            return ExprValue(VarValue(lhs.getBool()), true);
        }
        if ((op == Operator::DIV || op == Operator::MOD) && rhs.isConstexpr && !rhs.getBool())
        {
            hasError = true;
            return result;
        }
        if (!result.isConstexpr) return result;

        if (compare)
        {
            // 混合运算按 float 比较。纯整数可用 double 精确表示 32 位整数。
            double a = floating ? static_cast<double>(lhs.getFloat()) : lhs.getInt();
            double b = floating ? static_cast<double>(rhs.getFloat()) : rhs.getInt();
            bool value = false;
            switch (op)
            {
                case Operator::LT: value = a < b; break;
                case Operator::LE: value = a <= b; break;
                case Operator::GT: value = a > b; break;
                case Operator::GE: value = a >= b; break;
                case Operator::EQ: value = a == b; break;
                case Operator::NEQ: value = a != b; break;
                default: break;
            }
            result.value = VarValue(value);
        }
        else if (logical)
        {
            bool a = lhs.getBool(), b = rhs.getBool();
            result.value = VarValue(op == Operator::AND ? (a && b) : (a || b));
        }
        else if (floating)
        {
            float a = lhs.getFloat(), b = rhs.getFloat();
            switch (op)
            {
                case Operator::ADD: result.value = VarValue(a + b); break;
                case Operator::SUB: result.value = VarValue(a - b); break;
                case Operator::MUL: result.value = VarValue(a * b); break;
                case Operator::DIV: result.value = VarValue(a / b); break;
                default: break;
            }
        }
        else
        {
            // 暂用 64 位计算两个 i32，最后截回 32 位，与本次生成的 LLVM 运算一致。
            long long a = lhs.getInt(), b = rhs.getInt(), value = 0;
            switch (op)
            {
                case Operator::ADD: value = a + b; break;
                case Operator::SUB: value = a - b; break;
                case Operator::MUL: value = a * b; break;
                case Operator::DIV: value = a / b; break;
                case Operator::MOD: value = a % b; break;
                default: break;
            }
            result.value = VarValue(static_cast<int>(value));
        }
        return result;
    }
}
