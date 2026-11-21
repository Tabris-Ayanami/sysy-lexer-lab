#include <frontend/ast/visitor/sementic_check/ast_checker.h>

namespace FE::AST
{
    bool ASTChecker::visit(ExprStmt& node)
    {
        if (!node.expr) return true;  // 单独的分号没有子表达式。
        bool ok = apply(*this, *node.expr);
        node.attr = node.expr->attr;  // 语句树也显示表达式的类型。
        return ok;
    }

    bool ASTChecker::visit(FuncDeclStmt& node)
    {
        // 先登记函数名字，递归调用才能找到自己的声明。
        const std::string& name = node.entry->getName();
        if (symTable.containsHere(node.entry) || funcDecls.count(node.entry))
            return fail(node, "redefinition of " + name);
        funcDecls[node.entry] = &node;
        currentFunction = &node;
        curFuncRetType = node.retType;
        node.attr.val.value.type = node.retType;
        funcHasReturn = false;
        bool ok = true;
        if (name == "main")
        {
            mainExists = true;
            if (node.retType != intType || (node.params && !node.params->empty()))
                ok = fail(node, "main must have signature int main()");
        }
        auto checkFunctionBody = [&]() {
            symTable.enterScope();  // 形参与函数最外层局部变量处于同一层。
            bool bodyOK = true;
            if (node.params)
                for (auto* param : *node.params) bodyOK = apply(*this, *param) && bodyOK;
            bodyOK = checkBlock(static_cast<BlockStmt&>(*node.body), false) && bodyOK;
            symTable.exitScope();
            return bodyOK;
        };
        size_t beforeBody = errors.size();
        retryTensorBody = false;
        bool bodyOK = checkFunctionBody();
        if (retryTensorBody && !node.attr.dims.empty())
        {
            // 递归调用在前、确定形状的 return 在后时，用推断出的形状再检查一遍。
            for (size_t i = beforeBody; i < failedNodes.size(); ++i) failedNodes[i]->attr.error.clear();
            failedNodes.resize(beforeBody);
            errors.resize(beforeBody);
            funcHasReturn = false;
            bodyOK = checkFunctionBody();
        }
        ok = bodyOK && ok;
        if (node.retType != voidType && name != "main" && !funcHasReturn)
            ok = fail(node, "non-void function requires a return value") && ok;
        currentFunction = nullptr;
        curFuncRetType = voidType;
        return ok;
    }

    bool ASTChecker::visit(VarDeclStmt& node)
    {
        bool ok = apply(*this, *node.decl);
        node.attr.val = node.decl->attr.val;
        return ok;
    }

    bool ASTChecker::checkBlock(BlockStmt& block, bool newScope)
    {
        if (newScope) symTable.enterScope();
        bool ok = true;
        for (auto* item : *block.stmts) ok = apply(*this, *item) && ok;
        if (newScope) symTable.exitScope();
        return ok;
    }

    bool ASTChecker::visit(BlockStmt& node) { return checkBlock(node, true); }

    bool ASTChecker::visit(ReturnStmt& node)
    {
        // 先标注子表达式，再核对函数的返回类型。
        bool ok = !node.retExpr || apply(*this, *node.retExpr);
        if (!currentFunction) return fail(node, "return outside a function");
        if (!node.retExpr)
        {
            if (curFuncRetType == voidType) return ok;
            return fail(node, "missing return value");
        }
        if (!ok) return false;
        if (curFuncRetType == voidType) return fail(node, "void function cannot return a value");

        auto& result = node.retExpr->attr;
        Type* type = result.val.value.type;
        if (isTensor(curFuncRetType))
        {
            if (type != curFuncRetType || result.dims.empty() || result.dims.front() < 0)
                return fail(node, "tensor return requires the declared element type and a fixed shape");
            auto& shape = currentFunction->attr.dims;
            if (shape.empty()) shape = result.dims;  // 从 return 推断函数头没有写出的返回形状。
            if (shape != result.dims) return fail(node, "inconsistent shapes of returned tensors");
        }
        else if (!isScalar(type)) return fail(node, "return value must be a scalar");
        node.attr.val.value.type = curFuncRetType;
        node.attr.dims = result.dims;
        funcHasReturn = true;
        return true;
    }

    bool ASTChecker::visit(WhileStmt& node)
    {
        bool ok = apply(*this, *node.cond);
        if (ok && !isScalar(node.cond->attr.val.value.type)) ok = fail(*node.cond, "condition must be a scalar");
        ++loopDepth;  // 此时访问的 break/continue 属于这个循环。
        ok = apply(*this, *node.body) && ok;
        --loopDepth;
        return ok;
    }

    bool ASTChecker::visit(IfStmt& node)
    {
        bool ok = apply(*this, *node.cond);
        if (ok && !isScalar(node.cond->attr.val.value.type)) ok = fail(*node.cond, "condition must be a scalar");
        ok = apply(*this, *node.thenStmt) && ok;
        if (node.elseStmt) ok = apply(*this, *node.elseStmt) && ok;
        return ok;
    }

    bool ASTChecker::visit(BreakStmt& node) { return loopDepth > 0 || fail(node, "break outside a loop"); }
    bool ASTChecker::visit(ContinueStmt& node) { return loopDepth > 0 || fail(node, "continue outside a loop"); }

    bool ASTChecker::visit(ForStmt& node)
    {
        // 框架保留的 for 节点沿用 while 的条件检查。
        symTable.enterScope();
        bool ok = !node.init || apply(*this, *node.init);
        if (node.cond)
        {
            if (!apply(*this, *node.cond)) ok = false;
            else if (!isScalar(node.cond->attr.val.value.type)) ok = fail(*node.cond, "condition must be a scalar");
        }
        if (node.step) ok = apply(*this, *node.step) && ok;
        ++loopDepth;
        if (node.body) ok = apply(*this, *node.body) && ok;
        --loopDepth;
        symTable.exitScope();
        return ok;
    }
}
