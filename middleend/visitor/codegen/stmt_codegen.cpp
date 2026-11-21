#include <middleend/visitor/codegen/ast_codegen.h>

namespace ME
{
    using namespace FE::AST;

    void ASTCodeGen::visit(FuncDeclStmt& node, Module* m)
    {
        // 普通函数直接用 LLVM 返回值，张量函数由调用者多传一个结果指针。
        bool tensorResult = isTensor(node.retType);
        returnType = tensorResult ? DataType::VOID : convert(node.retType);
        auto* definition = new FuncDefInst(returnType, node.entry->getName());
        auto* function = new Function(definition);
        m->functions.push_back(function);
        enterFunc(function);
        entryBlock = createBlock();
        Block* body = createBlock();
        enterBlock(entryBlock);

        reg2attr.clear();
        parameterLengths.clear();
        name2reg.enterScope();
        returnBuffer = nullptr;
        if (tensorResult)
        {
            returnBuffer = getRegOperand(getNewRegId());
            definition->argRegs.emplace_back(DataType::PTR, returnBuffer);
        }
        if (node.params)
        {
            for (auto* param : *node.params)
            {
                bool array = !param->attr.dims.empty();
                DataType type = array ? DataType::PTR : convert(param->type);
                auto* incoming = getRegOperand(getNewRegId());
                definition->argRegs.emplace_back(type, incoming);
                Operand* ptr = incoming;
                if (!array)
                {
                    ptr = allocate(type);  // 标量形参复制到自己的槽位，函数体可以给它赋值。
                    insert(createStoreInst(type, incoming, ptr));
                }
                else if (isTensor(param->type))
                {
                    auto* length = getRegOperand(getNewRegId());
                    definition->argRegs.emplace_back(DataType::I32, length);  // 记录 [] 的实际长度。
                    parameterLengths[ptr->getRegNum()] = length;
                }
                auto reg = ptr->getRegNum();
                name2reg.addSymbol(param->entry, reg);
                VarAttr attr(param->type);
                attr.arrayDims = param->attr.dims;
                reg2attr.emplace(reg, attr);
            }
        }

        enterBlock(body);
        auto& outer = static_cast<BlockStmt&>(*node.body);
        for (auto* statement : *outer.stmts)
        {
            if (terminated()) break;  // 这一条路径已 return，后面的语句不会执行。
            apply(*this, *statement, m);
        }
        if (!terminated())
        {
            // 合流块即使不可达，也需要合法终结指令，LLVM 才能读取它。
            if (returnType == DataType::VOID) insert(createRetInst());
            else if (returnType == DataType::F32) insert(createRetInst(0.0f));
            else insert(createRetInst(0));
        }
        entryBlock->insert(createBranchInst(body->blockId));  // 所有入口分配之后才跳到函数体。
        name2reg.exitScope();
        exitBlock();
        exitFunc();
    }

    void ASTCodeGen::visit(VarDeclStmt& node, Module* m) { apply(*this, *node.decl, m); }

    void ASTCodeGen::visit(BlockStmt& node, Module* m)
    {
        name2reg.enterScope();
        for (auto* statement : *node.stmts)
        {
            if (terminated()) break;
            apply(*this, *statement, m);
        }
        name2reg.exitScope();  // 恢复进入块之前的变量地址映射。
    }

    void ASTCodeGen::visit(ExprStmt& node, Module* m)
    {
        if (node.expr) evaluate(*node.expr, m);  // 调用和赋值的副作用仍然需要生成。
    }

    void ASTCodeGen::visit(ReturnStmt& node, Module* m)
    {
        if (!node.retExpr)
        {
            insert(createRetInst());
            return;
        }
        auto& expr = *node.retExpr;
        auto* value = evaluate(expr, m);
        if (isTensor(expr.attr.val.value.type))
        {
            auto count = elementCount(expr.attr.dims, firstLength);
            copyTensor(convert(elementType(expr.attr.val.value.type)), returnBuffer, value, count);
            insert(createRetInst());  // 结果已经写进调用者提供的空间。
        }
        else
        {
            value = changeType(value, convert(expr.attr.val.value.type), returnType);
            insert(new RetInst(returnType, value));
        }
    }

    void ASTCodeGen::visit(IfStmt& node, Module* m)
    {
        auto* yes = createBlock();
        auto* end = createBlock();
        auto* no = node.elseStmt ? createBlock() : end;
        auto* test = evaluate(*node.cond, m);
        branch(changeType(test, convert(node.cond->attr.val.value.type), DataType::I1), yes, no);
        enterBlock(yes);
        apply(*this, *node.thenStmt, m);
        jump(end);
        if (node.elseStmt)
        {
            enterBlock(no);
            apply(*this, *node.elseStmt, m);
            jump(end);
        }
        enterBlock(end);  // 后面的语句从两条分支的合流处继续。
    }

    void ASTCodeGen::visit(WhileStmt& node, Module* m)
    {
        auto* cond = createBlock();
        auto* body = createBlock();
        auto* end = createBlock();
        jump(cond);
        enterBlock(cond);
        auto* test = evaluate(*node.cond, m);
        branch(changeType(test, convert(node.cond->attr.val.value.type), DataType::I1), body, end);
        loops.emplace_back(cond, end);  // continue 重算条件，break 跳到循环外。
        enterBlock(body);
        apply(*this, *node.body, m);
        jump(cond);
        loops.pop_back();
        enterBlock(end);
    }

    void ASTCodeGen::visit(BreakStmt&, Module*) { jump(loops.back().second); }
    void ASTCodeGen::visit(ContinueStmt&, Module*) { jump(loops.back().first); }

    void ASTCodeGen::visit(ForStmt& node, Module* m)
    {
        // 框架保留的 for 节点。与 while 相比，continue 先跳到步进块。
        name2reg.enterScope();
        if (node.init) apply(*this, *node.init, m);
        auto* cond = createBlock();
        auto* body = createBlock();
        auto* step = createBlock();
        auto* end = createBlock();
        jump(cond);
        enterBlock(cond);
        if (node.cond)
        {
            auto* test = evaluate(*node.cond, m);
            branch(changeType(test, convert(node.cond->attr.val.value.type), DataType::I1), body, end);
        }
        else jump(body);
        loops.emplace_back(step, end);
        enterBlock(body);
        if (node.body) apply(*this, *node.body, m);
        jump(step);
        loops.pop_back();
        enterBlock(step);
        if (node.step) evaluate(*node.step, m);
        jump(cond);
        enterBlock(end);
        name2reg.exitScope();
    }
}
