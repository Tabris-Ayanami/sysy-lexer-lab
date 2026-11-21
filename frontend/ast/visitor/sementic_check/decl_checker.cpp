#include <frontend/ast/visitor/sementic_check/ast_checker.h>
#include <limits>
#include <cmath>

namespace FE::AST
{
    bool ASTChecker::visit(Initializer& node)
    {
        bool ok = apply(*this, *node.init_val);
        node.attr = node.init_val->attr;  // 单个初值的属性和里面的表达式相同。
        return ok;
    }

    bool ASTChecker::visit(InitializerList& node)
    {
        bool ok = true;
        if (node.init_list)
            for (auto* init : *node.init_list) ok = apply(*this, *init) && ok;
        return ok;
    }

    bool ASTChecker::readDimensions(std::vector<ExprNode*>* expressions, std::vector<int>& dims,
        bool parameter, bool tensor)
    {
        if (!expressions) return true;
        int count = 1;
        for (size_t i = 0; i < expressions->size(); ++i)
        {
            auto& expr = *(*expressions)[i];
            if (!apply(*this, expr)) return false;
            auto& value = expr.attr.val;
            // Yacc 用一个字面量 -1 代表空的 []。源码里的 [-1] 是一个一元表达式。
            if (parameter && i == 0 && expr.isLiteralExpr() && value.value.type == intType && value.getInt() == -1)
            {
                dims.push_back(-1);
                continue;
            }
            if (!value.isConstexpr || (value.value.type != intType && value.value.type != llType))
                return fail(expr, "array or tensor dimension must be a constant integer");
            long long length = value.getLL();
            if (length < 0 || (tensor && length == 0) ||
                length > std::numeric_limits<int>::max() / count)
                return fail(expr, "invalid or too large array or tensor dimension");
            dims.push_back(static_cast<int>(length));
            if (length != 0) count *= static_cast<int>(length);
        }
        return true;
    }

    bool ASTChecker::flattenInitializer(InitDecl& init, VarDeclarator& variable, size_t depth, int start, int length)
    {
        // 把树状初值列表转成按行排列的 (下标, 表达式)。
        auto& dims = variable.variable.arrayDims;
        Type* base = elementType(variable.variable.type);
        if (init.singleInit)
        {
            bool ok = apply(*this, init);
            if (!ok) return false;
            if (!isScalar(init.attr.val.value.type)) return fail(init, "array or tensor elements need scalar values");
            if (length == 0) return fail(init, "too many initializer elements");
            variable.values.emplace_back(start, static_cast<Initializer&>(init).init_val);
            return true;
        }

        if (isTensor(variable.variable.type) && depth >= dims.size())
            return fail(init, "initializer braces are nested deeper than the tensor rank");
        init.attr.val.value.type = variable.variable.type;
        init.attr.dims.assign(dims.begin() + depth, dims.end());
        auto* values = static_cast<InitializerList&>(init).init_list;
        if (!values) return true;
        int used = 0;
        bool ok = true;
        for (auto* child : *values)
        {
            if (used == length) return fail(*child, "too many initializer elements");

            size_t childDepth = dims.size();  // 单个表达式只填一个元素。
            int width = 1;
            if (!child->singleInit && depth < dims.size())
            {
                // 内层花括号代表一整个子数组。选一个已经对齐的最大子数组。
                childDepth = depth + 1;
                width = countElements(dims, childDepth);
                while (childDepth < dims.size() && used % width != 0)
                {
                    ++childDepth;
                    width = countElements(dims, childDepth);
                }
            }
            if (width > length - used) return fail(*child, "initializer does not fit this dimension");
            ok = flattenInitializer(*child, variable, childDepth, start + used, width) && ok;
            used += width;  // 包含没有写出来的尾部零，下一组从下一个子数组开始。
        }
        if (dims.empty()) init.attr.val.value.type = base;
        return ok;
    }

    bool ASTChecker::visit(VarDeclarator& node)
    {
        auto& lhs = static_cast<LeftValExpr&>(*node.lval);  // 声明节点中的左值就是变量名与维度。
        auto& attr = node.variable;
        auto* entry = lhs.entry;
        if (symTable.containsHere(entry) || (symTable.isGlobalScope() && funcDecls.count(entry)))
            return fail(node, "redefinition of " + entry->getName());

        attr = VarAttr(declarationType, constDeclaration, symTable.getScopeDepth());
        node.values.clear();
        const bool tensor = isTensor(attr.type);
        if (!readDimensions(lhs.indices, attr.arrayDims, false, tensor)) return false;
        if (tensor && attr.arrayDims.empty()) return fail(node, "tensor declaration needs at least one dimension");

        lhs.attr.val.value.type = attr.type;
        lhs.attr.dims = attr.arrayDims;
        node.attr.val.value.type = attr.type;
        node.attr.dims = attr.arrayDims;
        bool constant = attr.isConstDecl || symTable.isGlobalScope();
        int length = countElements(attr.arrayDims);
        Type* base = elementType(attr.type);

        if (node.init && node.init->singleInit && tensor)
        {
            // 张量除了花括号，还可以用一个具有同一类型和形状的张量表达式初始化。
            if (!apply(*this, *node.init)) return false;
            auto& value = node.init->attr;
            if (value.val.value.type != attr.type || !matchingShape(attr.arrayDims, value.dims))
                return fail(*node.init, "tensor initializer must match element type and shape");
            if (constant)
            {
                if (!value.val.isConstexpr) return fail(*node.init, "initializer must be constant");
                attr.initList = value.elements;
            }
        }
        else if (node.init)
        {
            if (node.init->singleInit && !attr.arrayDims.empty())
                return fail(*node.init, "an array initializer requires braces");
            if (!flattenInitializer(*node.init, node, 0, 0, length)) return false;
            if (constant)
            {
                // 只在出现显式非零初值时分配完整常量表。空表表示全零。
                for (const auto& [index, expr] : node.values)
                {
                    if (!expr->attr.val.isConstexpr) return fail(*expr, "initializer must be constant");
                    VarValue value = convertConstant(base, expr->attr.val.value);
                    if (value.getBool() || (base == floatType && std::signbit(value.getFloat())))
                    {
                        if (attr.initList.empty()) attr.initList.resize(length, convertConstant(base, VarValue(0)));
                        attr.initList[index] = value;
                    }
                }
            }
        }
        symTable.addSymbol(entry, attr);  // 后续声明与语句可以使用这个变量。
        if (symTable.isGlobalScope()) glbSymbols.emplace(entry, attr);
        return true;
    }

    bool ASTChecker::visit(ParamDeclarator& node)
    {
        if (symTable.containsHere(node.entry)) return fail(node, "duplicate parameter " + node.entry->getName());
        VarAttr attr(node.type, false, symTable.getScopeDepth());
        bool tensor = isTensor(node.type);
        if (!readDimensions(node.dims, attr.arrayDims, true, tensor)) return false;
        if (tensor && (attr.arrayDims.empty() || attr.arrayDims.front() != -1))
            return fail(node, "tensor parameter must start with an empty []");
        node.attr.dims = attr.arrayDims;
        node.attr.val.value.type = node.type;
        if (!tensor && !attr.arrayDims.empty())
            node.attr.val.value.type = TypeFactory::getPtrType(node.type);  // 普通数组形参退化为指针。
        symTable.addSymbol(node.entry, attr);
        return true;
    }

    bool ASTChecker::visit(VarDeclaration& node)
    {
        declarationType = node.type;        // 同一个 int a,b; 中的所有变量都共享类型。
        constDeclaration = node.isConstDecl;
        node.attr.val.value.type = node.type;
        bool ok = true;
        for (auto* var : *node.decls) ok = apply(*this, *var) && ok;
        return ok;
    }
}
