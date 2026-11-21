#include <frontend/ast/visitor/sementic_check/ast_checker.h>
#include <limits>

namespace FE::AST
{
    bool ASTChecker::visit(LeftValExpr& node)
    {
        node.attr.val = ExprValue();
        node.attr.elements.clear();
        VarAttr* variable = symTable.getSymbol(node.entry);
        if (!variable) return fail(node, "undeclared identifier " + node.entry->getName());
        const auto& dims = variable->arrayDims;
        size_t n = node.indices ? node.indices->size() : 0;
        if (n > dims.size()) return fail(node, "too many indices");
        bool tensor = isTensor(variable->type);
        if (tensor && n != 0 && n != dims.size()) return fail(node, "tensor indexing needs one index per dimension");

        bool knownIndex = true;
        int index = 0;
        for (size_t i = 0; i < n; ++i)
        {
            auto& expr = *(*node.indices)[i];
            if (!apply(*this, expr)) return false;
            auto& value = expr.attr.val;
            if (value.value.type != intType && value.value.type != llType && value.value.type != boolType)
                return fail(expr, "subscript must be an integer");
            if (!value.isConstexpr) knownIndex = false;
            if (knownIndex)
            {
                int at = value.getInt();
                // 有些教学样例在分支里包含越界访问。越界的值不参与常量折叠。
                if (at < 0 || dims[i] == -1 || at >= dims[i]) knownIndex = false;
                else index += at * countElements(dims, i + 1);
            }
        }
        node.attr.dims.assign(dims.begin() + n, dims.end());
        Type* base = elementType(variable->type);
        if (node.attr.dims.empty()) node.attr.val.value.type = base;
        else if (tensor) node.attr.val.value.type = variable->type;
        else node.attr.val.value.type = TypeFactory::getPtrType(base);

        if (variable->isConstDecl && knownIndex)
        {
            if (node.attr.dims.empty())
            {
                const auto& data = variable->initList;
                VarValue value = data.empty() ? convertConstant(base, VarValue(0)) : data[index];
                node.attr.val = ExprValue(value, true);
            }
            else if (tensor && n == 0)
            {
                node.attr.val.isConstexpr = true;
                node.attr.elements = variable->initList;
                if (node.attr.elements.empty())
                    node.attr.elements.resize(countElements(dims), convertConstant(base, VarValue(0)));
            }
        }
        return true;
    }

    bool ASTChecker::visit(LiteralExpr& node)
    {
        node.attr.val = ExprValue(node.literal, true);  // 数字由 Flex 转好，直接使用。
        return true;
    }

    bool ASTChecker::visit(UnaryExpr& node)
    {
        if (!apply(*this, *node.expr)) return false;
        const auto& operand = node.expr->attr;
        Type* type = operand.val.value.type;
        node.attr.op = node.op;
        bool error = false;
        if (isTensor(type))
        {
            if (node.op != Operator::ADD && node.op != Operator::SUB) return fail(node, "invalid unary tensor operator");
            node.attr.val.value.type = type;
            node.attr.dims = operand.dims;
            node.attr.val.isConstexpr = operand.val.isConstexpr;
            node.attr.elements.clear();
            for (const auto& value : operand.elements)
                node.attr.elements.push_back(typeInfer(ExprValue(value, true), node.op, node, error).value);
        }
        else
        {
            if (!isScalar(type)) return fail(node, "unary operator needs a scalar");
            node.attr.val = typeInfer(operand.val, node.op, node, error);
        }
        if (error) return fail(node, "invalid constant unary operation");
        return true;
    }

    bool ASTChecker::visit(BinaryExpr& node)
    {
        // 两棵子树都要检查，语义错误不会改变编译器访问后一棵树的顺序。
        bool lhsOK = apply(*this, *node.lhs);
        bool rhsOK = apply(*this, *node.rhs);
        if (!lhsOK || !rhsOK) return false;
        const auto& left = node.lhs->attr;
        const auto& right = node.rhs->attr;
        Type* lhs = left.val.value.type;
        Type* rhs = right.val.value.type;
        node.attr.op = node.op;

        if (node.op == Operator::ASSIGN)
        {
            auto* target = dynamic_cast<LeftValExpr*>(node.lhs);
            if (!target) return fail(node, "assignment needs a variable");
            if (symTable.getSymbol(target->entry)->isConstDecl) return fail(node, "cannot assign to const variable");
            if (isTensor(lhs))
            {
                if (lhs != rhs || !matchingShape(left.dims, right.dims))
                    return fail(node, "tensor assignment must match element type and shape");
                node.attr.dims = left.dims;
            }
            else if (!isScalar(lhs) || !isScalar(rhs)) return fail(node, "scalar assignment needs two scalars");
            node.attr.val.value.type = lhs;
            return true;
        }

        if (isTensor(lhs) || isTensor(rhs) || node.op == Operator::MATMUL) return tensorBinary(node);
        if (!isScalar(lhs) || !isScalar(rhs)) return fail(node, "operator needs scalar operands");
        if (node.op == Operator::MOD && (lhs == floatType || rhs == floatType))
            return fail(node, "remainder requires integer operands");
        bool error = false;
        node.attr.val = typeInfer(left.val, right.val, node.op, node, error);
        if (error) return fail(node, "constant divisor is zero");
        return true;
    }

    bool ASTChecker::tensorBinary(BinaryExpr& node)
    {
        const auto& left = node.lhs->attr;
        const auto& right = node.rhs->attr;
        Type* lhs = left.val.value.type;
        Type* rhs = right.val.value.type;
        bool leftTensor = isTensor(lhs);
        bool rightTensor = isTensor(rhs);
        Type* result = leftTensor ? lhs : rhs;
        Type* base = elementType(result);
        bool matrix = node.op == Operator::MATMUL;
        switch (node.op)
        {
            case Operator::MOD:
                if (base != intType) return fail(node, "tensor remainder requires int elements");
                break;
            case Operator::ADD: case Operator::SUB: case Operator::MUL: case Operator::DIV: case Operator::MATMUL:
                break;
            default: return fail(node, "comparison or logical operator cannot use tensors");
        }
        // SysY 的比较结果和 lexer 暂存的大整数字面量都属于整数表达式。
        // 普通数组指针没有张量运算，不能只按其指向的元素类型来判断。
        Type* leftBase = leftTensor ? elementType(lhs) : lhs;
        Type* rightBase = rightTensor ? elementType(rhs) : rhs;
        if (leftBase == boolType || leftBase == llType) leftBase = intType;
        if (rightBase == boolType || rightBase == llType) rightBase = intType;
        if (leftBase != base || rightBase != base)
            return fail(node, "tensor operands must have the same element type");
        if (matrix)
        {
            if (!leftTensor || !rightTensor || left.dims.size() != 2 || right.dims.size() != 2)
                return fail(node, "@ requires two rank-2 tensors");
            if (right.dims[0] != -1 && left.dims[1] != right.dims[0])
                return fail(node, "@ inner dimensions must match");
            if (left.dims[0] > std::numeric_limits<int>::max() / right.dims[1])
                return fail(node, "@ result has too many elements");
            node.attr.dims = {left.dims[0], right.dims[1]};
        }
        else
        {
            if (leftTensor && rightTensor && !matchingShape(left.dims, right.dims))
                return fail(node, "element-wise tensor operands must have the same shape");
            // 优先采用已知形状。未知的首维在 IR 中和已知长度比较。
            node.attr.dims = leftTensor ? left.dims : right.dims;
            if (leftTensor && rightTensor && node.attr.dims.front() == -1)
                node.attr.dims.front() = right.dims.front();
        }
        node.attr.val.value.type = result;

        if (!left.val.isConstexpr || !right.val.isConstexpr) return true;
        node.attr.val.isConstexpr = true;
        node.attr.elements.clear();
        bool error = false;
        if (matrix)
        {
            for (int i = 0; i < left.dims[0]; ++i)
                for (int j = 0; j < right.dims[1]; ++j)
                {
                    ExprValue sum(convertConstant(base, VarValue(0)), true);
                    for (int k = 0; k < left.dims[1]; ++k)
                    {
                        ExprValue a(left.elements[i * left.dims[1] + k], true);
                        ExprValue b(right.elements[k * right.dims[1] + j], true);
                        ExprValue product = typeInfer(a, b, Operator::MUL, node, error);
                        sum = typeInfer(sum, product, Operator::ADD, node, error);
                    }
                    node.attr.elements.push_back(sum.value);
                }
        }
        else
        {
            for (int i = 0; i < countElements(node.attr.dims); ++i)
            {
                ExprValue a(leftTensor ? left.elements[i] : left.val.value, true);
                ExprValue b(rightTensor ? right.elements[i] : right.val.value, true);
                auto value = typeInfer(a, b, node.op, node, error);
                if (error) return fail(node, "constant tensor divisor is zero");
                node.attr.elements.push_back(value.value);
            }
        }
        return true;
    }

    bool ASTChecker::visit(CallExpr& node)
    {
        auto found = funcDecls.find(node.func);
        if (found == funcDecls.end() || symTable.getSymbol(node.func))
            return fail(node, "undeclared function " + node.func->getName());
        const auto& function = *found->second;
        size_t actual = node.args ? node.args->size() : 0;
        size_t expected = function.params ? function.params->size() : 0;
        bool ok = true;
        if (node.args)
            for (auto* argument : *node.args) ok = apply(*this, *argument) && ok;
        if (actual != expected) return fail(node, "wrong number of arguments for " + node.func->getName());
        if (!ok) return false;

        for (size_t i = 0; i < actual; ++i)
        {
            auto& argument = *(*node.args)[i];
            const auto& param = (*function.params)[i]->attr;
            const auto& arg = argument.attr;
            Type* wanted = param.val.value.type;
            Type* got = arg.val.value.type;
            bool matches;
            if (isTensor(wanted)) matches = wanted == got && matchingShape(param.dims, arg.dims);
            else if (wanted->getTypeGroup() == TypeGroup::POINTER)
            {
                // 框架允许一维指针访问多维数组的连续元素。
                matches = wanted == got && (param.dims.size() <= 1 || matchingShape(param.dims, arg.dims));
            }
            else matches = isScalar(got);
            if (!matches) ok = fail(argument, "argument " + std::to_string(i + 1) + " has incompatible type") && ok;
        }
        node.attr.val.value.type = function.retType;
        node.attr.dims = function.attr.dims;
        if (isTensor(function.retType) && node.attr.dims.empty())
        {
            if (currentFunction == &function) retryTensorBody = true;
            return fail(node, "tensor return shape is not known yet");
        }
        return ok;
    }

    bool ASTChecker::visit(CommaExpr& node)
    {
        bool ok = true;
        if (node.exprs)
            for (auto* expr : *node.exprs)
            {
                ok = apply(*this, *expr) && ok;
                node.attr = expr->attr;  // 最后一项的类型是整个逗号表达式的类型。
            }
        return ok;
    }
}
