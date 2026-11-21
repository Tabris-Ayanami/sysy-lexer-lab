#include <middleend/visitor/codegen/ast_codegen.h>

namespace ME
{
    using namespace FE::AST;

    void ASTCodeGen::visit(Initializer& node, Module* m) { result = evaluate(*node.init_val, m); }
    void ASTCodeGen::visit(InitializerList&, Module*) {}  // 初值表已由语义检查按元素展开。
    void ASTCodeGen::visit(ParamDeclarator&, Module*) {}  // 形参地址由函数入口统一分配。

    void ASTCodeGen::visit(VarDeclarator& node, Module* m)
    {
        auto& lhs = static_cast<LeftValExpr&>(*node.lval);
        auto& var = node.variable;
        DataType type = convert(elementType(var.type));
        auto* ptr = allocate(type, var.arrayDims);
        auto reg = ptr->getRegNum();
        if (node.init && isTensor(var.type) && node.init->singleInit)
        {
            // 求右值时可能用到外层同名变量，先求值，再把新名字放进当前作用域。
            auto* expr = static_cast<Initializer&>(*node.init).init_val;
            auto* source = evaluate(*expr, m);
            checkLength(getImmeI32Operand(var.arrayDims.front()), firstLength);
            copyTensor(type, ptr, source, elementCount(var.arrayDims, getImmeI32Operand(var.arrayDims.front())));
        }
        else if (node.init)
        {
            int count = 1;
            for (int dim : var.arrayDims) count *= dim;
            if (static_cast<size_t>(count) != node.values.size())
            {
                // 没有提供的初值都填零。数组连续存放，每个 int/float 占四字节。
                auto bytes = static_cast<int>(static_cast<unsigned>(count) * 4u);
                CallInst::argList args = {{DataType::PTR, ptr}, {DataType::I8, getImmeI32Operand(0)},
                    {DataType::I32, getImmeI32Operand(bytes)}, {DataType::I1, getImmeI32Operand(0)}};
                insert(createCallInst(DataType::VOID, "llvm.memset.p0.i32", args));
            }
            for (auto [index, expr] : node.values)
            {
                Operand* value = evaluate(*expr, m);
                value = changeType(value, convert(expr->attr.val.value.type), type);
                Operand* dest = ptr;
                if (!var.arrayDims.empty()) dest = offset(type, ptr, getImmeI32Operand(index));
                insert(createStoreInst(type, value, dest));
            }
        }
        name2reg.addSymbol(lhs.entry, reg);
        reg2attr.emplace(reg, var);  // 之后的下标运算会用到原声明的形状。
    }

    void ASTCodeGen::visit(VarDeclaration& node, Module* m)
    {
        for (auto* item : *node.decls) apply(*this, *item, m);
    }
}
