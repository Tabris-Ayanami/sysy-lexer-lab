#include <middleend/visitor/codegen/ast_codegen.h>

namespace ME
{
    using ASTOp = FE::AST::Operator;
    using namespace FE::AST;

    Operand* ASTCodeGen::evaluate(ExprNode& expr, Module* m)
    {
        firstLength = nullptr;
        auto& value = expr.attr.val;
        if (value.isConstexpr && isScalar(value.value.type))
            return immediate(convert(value.value.type), value.value);  // 已经在语义检查中算出的标量。
        apply(*this, expr, m);
        return result;
    }

    Operand* ASTCodeGen::address(LeftValExpr& node, Module* m)
    {
        // 局部变量和形参从寄存器表取地址，全局变量的地址直接写成 @名字。
        auto reg = name2reg.getReg(node.entry);
        bool global = reg == static_cast<size_t>(-1);
        const auto& var = global ? glbSymbols.at(node.entry) : reg2attr.at(reg);
        Operand* ptr = global ? static_cast<Operand*>(getGlobalOperand(node.entry->getName())) : getRegOperand(reg);
        firstLength = nullptr;
        if (!node.indices)
        {
            if (isTensor(var.type))
            {
                if (var.arrayDims.front() == -1) firstLength = parameterLengths.at(reg);
                else firstLength = getImmeI32Operand(var.arrayDims.front());
            }
            return ptr;
        }

        // 例如 a[i][j] 的线性下标是 i * 列数 + j。
        Operand* index = getImmeI32Operand(0);
        for (size_t i = 0; i < node.indices->size(); ++i)
        {
            auto& subscript = *(*node.indices)[i];
            auto* part = evaluate(subscript, m);
            part = changeType(part, convert(subscript.attr.val.value.type), DataType::I32);
            int stride = 1;
            for (size_t j = i + 1; j < var.arrayDims.size(); ++j) stride *= var.arrayDims[j];
            if (stride != 1) part = calculate(Operator::MUL, DataType::I32, part, getImmeI32Operand(stride));
            if (i == 0) index = part;
            else index = calculate(Operator::ADD, DataType::I32, index, part);
        }
        return offset(convert(elementType(var.type)), ptr, index);
    }

    void ASTCodeGen::visit(LeftValExpr& node, Module* m)
    {
        auto* ptr = address(node, m);
        if (node.attr.dims.empty()) result = read(convert(node.attr.val.value.type), ptr);  // 完整下标得到标量。
        else result = ptr;  // 整个数组、子数组、张量作为地址使用。
    }

    void ASTCodeGen::visit(LiteralExpr& node, Module*) { result = immediate(convert(node.literal.type), node.literal); }

    Operand* ASTCodeGen::scalarBinary(ASTOp op, DataType type, Operand* left, Operand* right)
    {
        // 比较产生 i1，算术结果维持转换后的操作数类型。
        bool floating = type == DataType::F32;
        ICmpOp integerCmp = ICmpOp::EQ;
        FCmpOp floatCmp = FCmpOp::OEQ;
        switch (op)
        {
            case ASTOp::LT: integerCmp = ICmpOp::SLT; floatCmp = FCmpOp::OLT; break;
            case ASTOp::LE: integerCmp = ICmpOp::SLE; floatCmp = FCmpOp::OLE; break;
            case ASTOp::GT: integerCmp = ICmpOp::SGT; floatCmp = FCmpOp::OGT; break;
            case ASTOp::GE: integerCmp = ICmpOp::SGE; floatCmp = FCmpOp::OGE; break;
            case ASTOp::EQ: break;
            case ASTOp::NEQ: integerCmp = ICmpOp::NE; floatCmp = FCmpOp::UNE; break;
            case ASTOp::ADD: return calculate(floating ? Operator::FADD : Operator::ADD, type, left, right);
            case ASTOp::SUB: return calculate(floating ? Operator::FSUB : Operator::SUB, type, left, right);
            case ASTOp::MUL: return calculate(floating ? Operator::FMUL : Operator::MUL, type, left, right);
            case ASTOp::DIV: return calculate(floating ? Operator::FDIV : Operator::DIV, type, left, right);
            case ASTOp::MOD: return calculate(Operator::MOD, type, left, right);
            default: ERROR("Unexpected scalar arithmetic operator");
        }
        auto* reg = getRegOperand(getNewRegId());
        if (floating) insert(new FcmpInst(type, floatCmp, left, right, reg));
        else insert(new IcmpInst(type, integerCmp, left, right, reg));
        return reg;
    }

    void ASTCodeGen::visit(UnaryExpr& node, Module* m)
    {
        auto* operand = evaluate(*node.expr, m);
        auto* type = node.expr->attr.val.value.type;
        if (node.op == ASTOp::ADD)
        {
            result = isTensor(type) ? operand : changeType(operand, convert(type), convert(node.attr.val.value.type));
            return;
        }
        if (node.op == ASTOp::NOT)
        {
            auto* condition = changeType(operand, convert(type), DataType::I1);
            result = calculate(Operator::BITXOR, DataType::I1, condition, getImmeI32Operand(1));
            return;
        }

        DataType base = convert(elementType(type));
        if (base == DataType::I1) base = DataType::I32;
        Operand* zero = base == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(-0.0f)) : getImmeI32Operand(0);
        if (!isTensor(type))
        {
            result = scalarBinary(ASTOp::SUB, base, zero, changeType(operand, convert(type), base));
            return;
        }

        auto* length = firstLength;
        auto* dest = allocateTensor(base, node.attr.dims, length);
        forEach(elementCount(node.attr.dims, length), [&](Operand* i) {
            auto* item = read(base, offset(base, operand, i));
            auto* value = scalarBinary(ASTOp::SUB, base, zero, item);
            insert(createStoreInst(base, value, offset(base, dest, i)));
        });
        result = dest;
        firstLength = length;
    }

    void ASTCodeGen::shortCircuit(BinaryExpr& node, Module* m)
    {
        auto* left = evaluate(*node.lhs, m);
        left = changeType(left, convert(node.lhs->attr.val.value.type), DataType::I1);
        Block* leftEnd = curBlock;  // 左边本身也可能有短路表达式。
        auto* rightStart = createBlock();
        auto* end = createBlock();
        bool isAnd = node.op == ASTOp::AND;
        if (isAnd) branch(left, rightStart, end);
        else branch(left, end, rightStart);

        enterBlock(rightStart);
        auto* right = evaluate(*node.rhs, m);  // 只有控制流到达这里才执行右侧。
        right = changeType(right, convert(node.rhs->attr.val.value.type), DataType::I1);
        Block* rightEnd = curBlock;
        jump(end);

        enterBlock(end);
        auto* reg = getRegOperand(getNewRegId());
        auto* phi = new PhiInst(DataType::I1, reg);
        phi->addIncoming(getImmeI32Operand(isAnd ? 0 : 1), getLabelOperand(leftEnd->blockId));
        phi->addIncoming(right, getLabelOperand(rightEnd->blockId));
        insert(phi);  // 根据从哪条边到达 end 选择值。
        result = reg;
    }

    void ASTCodeGen::visit(BinaryExpr& node, Module* m)
    {
        auto* lhs = node.lhs->attr.val.value.type;
        auto* rhs = node.rhs->attr.val.value.type;
        if (node.op == ASTOp::ASSIGN)
        {
            auto* dest = address(static_cast<LeftValExpr&>(*node.lhs), m);
            auto* destLength = firstLength;
            auto* source = evaluate(*node.rhs, m);
            if (isTensor(lhs))
            {
                checkLength(destLength, firstLength);
                copyTensor(convert(elementType(lhs)), dest, source, elementCount(node.lhs->attr.dims, destLength));
                result = dest;
                firstLength = destLength;
            }
            else
            {
                result = changeType(source, convert(rhs), convert(lhs));
                insert(createStoreInst(convert(lhs), result, dest));
            }
            return;
        }
        if (node.op == ASTOp::AND || node.op == ASTOp::OR) { shortCircuit(node, m); return; }
        if (isTensor(lhs) || isTensor(rhs)) { tensorBinary(node, m); return; }

        auto* left = evaluate(*node.lhs, m);
        auto* right = evaluate(*node.rhs, m);
        DataType type = lhs == floatType || rhs == floatType ? DataType::F32 : DataType::I32;
        left = changeType(left, convert(lhs), type);
        right = changeType(right, convert(rhs), type);
        result = scalarBinary(node.op, type, left, right);
    }

    void ASTCodeGen::visit(CallExpr& node, Module* m)
    {
        auto& decl = *funcDecls.at(node.func);
        const std::string& name = node.func->getName();
        CallInst::argList args;
        DataType type = convert(decl.retType);
        Operand* buffer = nullptr;
        if (isTensor(decl.retType))
        {
            buffer = allocate(convert(elementType(decl.retType)), node.attr.dims);
            args.emplace_back(DataType::PTR, buffer);  // 张量返回值由调用者分配。
            type = DataType::VOID;
        }
        if (node.args)
            for (size_t i = 0; i < node.args->size(); ++i)
            {
                auto& arg = *(*node.args)[i];
                Type* formal = (*decl.params)[i]->attr.val.value.type;
                auto* value = evaluate(arg, m);
                if (isTensor(formal))
                {
                    args.emplace_back(DataType::PTR, value);
                    args.emplace_back(DataType::I32, firstLength);  // 形参 [] 的实际长度。
                }
                else
                {
                    DataType wanted = convert(formal);
                    args.emplace_back(wanted, changeType(value, convert(arg.attr.val.value.type), wanted));
                }
            }
        if (type == DataType::VOID)
        {
            insert(createCallInst(type, name, args));
            result = buffer;
            if (buffer) firstLength = getImmeI32Operand(node.attr.dims.front());
        }
        else
        {
            size_t reg = getNewRegId();
            insert(createCallInst(type, name, args, reg));
            result = getRegOperand(reg);
        }
    }

    void ASTCodeGen::visit(CommaExpr& node, Module* m)
    {
        if (node.exprs)
            for (auto* expr : *node.exprs) result = evaluate(*expr, m);
    }
}
