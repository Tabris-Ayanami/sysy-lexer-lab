#include <middleend/visitor/codegen/ast_codegen.h>

namespace ME
{
    using ASTOp = FE::AST::Operator;
    using namespace FE::AST;

    Operand* ASTCodeGen::elementCount(const std::vector<int>& shape, Operand* first)
    {
        int innerSize = 1;
        for (size_t i = 1; i < shape.size(); ++i) innerSize *= shape[i];
        if (shape.front() >= 0) return getImmeI32Operand(shape.front() * innerSize);
        if (innerSize == 1) return first;
        return calculate(Operator::MUL, DataType::I32, first, getImmeI32Operand(innerSize));
    }

    Operand* ASTCodeGen::allocateTensor(DataType type, const std::vector<int>& shape, Operand* first)
    {
        if (shape.front() >= 0) return allocate(type, shape);
        // 动态的首维来自函数入口的隐藏形参，因此也可以在入口块计算容量。
        Block* saved = curBlock;
        enterBlock(entryBlock);
        Operand* count = elementCount(shape, first);
        Operand* ptr = allocate(type, {}, count);
        enterBlock(saved);
        return ptr;
    }

    void ASTCodeGen::forEach(Operand* count, const std::function<void(Operand*)>& body)
    {
        // 生成一个标准循环：index 从 0 开始，满足 index < count 才进入循环体。
        auto* before = curBlock;
        auto* check = createBlock();
        auto* loop = createBlock();
        auto* done = createBlock();
        jump(check);
        enterBlock(check);
        auto* index = getRegOperand(getNewRegId());
        auto* phi = new PhiInst(DataType::I32, index);
        phi->addIncoming(getImmeI32Operand(0), getLabelOperand(before->blockId));
        insert(phi);
        auto* fits = scalarBinary(ASTOp::LT, DataType::I32, index, count);
        branch(fits, loop, done);
        enterBlock(loop);
        body(index);
        auto* next = calculate(Operator::ADD, DataType::I32, index, getImmeI32Operand(1));
        phi->addIncoming(next, getLabelOperand(curBlock->blockId));  // 循环体也可能包含内层循环。
        jump(check);
        enterBlock(done);
    }

    void ASTCodeGen::checkLength(Operand* expected, Operand* actual)
    {
        // 类型检查已验证所有静态固定维度。这里比较两个运行时的首维。
        if (expected == actual) return;
        auto* same = scalarBinary(ASTOp::EQ, DataType::I32, expected, actual);
        auto* good = createBlock();
        auto* bad = createBlock();
        branch(same, good, bad);
        enterBlock(bad);
        insert(createCallInst(DataType::VOID, "llvm.trap"));
        jump(bad);  // trap 不会返回，这条边只是给基本块一个终结指令。
        enterBlock(good);
    }

    void ASTCodeGen::copyTensor(DataType type, Operand* dest, Operand* source, Operand* count)
    {
        if (dest == source) return;
        forEach(count, [&](Operand* i) {
            auto* value = read(type, offset(type, source, i));
            insert(createStoreInst(type, value, offset(type, dest, i)));
        });
    }

    void ASTCodeGen::tensorBinary(BinaryExpr& node, Module* m)
    {
        // 先计算两边一次，后续循环只从得到的缓冲区读值或反复用同一个标量。
        auto* left = evaluate(*node.lhs, m);
        auto* leftLength = firstLength;
        auto* right = evaluate(*node.rhs, m);
        auto* rightLength = firstLength;
        bool leftTensor = isTensor(node.lhs->attr.val.value.type);
        bool rightTensor = isTensor(node.rhs->attr.val.value.type);
        auto& shape = node.attr.dims;
        auto* length = leftTensor ? leftLength : rightLength;
        if (shape.front() >= 0) length = getImmeI32Operand(shape.front());
        DataType base = convert(elementType(node.attr.val.value.type));
        auto* dest = allocateTensor(base, shape, length);
        auto* count = elementCount(shape, length);

        if (node.op == ASTOp::MATMUL)
        {
            int shared = node.lhs->attr.dims[1];
            auto* columns = getImmeI32Operand(shape[1]);
            checkLength(getImmeI32Operand(shared), rightLength);
            auto* sum = allocate(base);
            Operand* zero = base == DataType::F32 ?
                static_cast<Operand*>(getImmeF32Operand(0.0f)) : getImmeI32Operand(0);
            forEach(count, [&](Operand* index) {
                // 每个输出位置 (i,j) 累加 A[i,k] * B[k,j]。
                auto* row = calculate(Operator::DIV, DataType::I32, index, columns);
                auto* col = calculate(Operator::MOD, DataType::I32, index, columns);
                auto* rowStart = calculate(Operator::MUL, DataType::I32, row, getImmeI32Operand(shared));
                insert(createStoreInst(base, zero, sum));
                forEach(getImmeI32Operand(shared), [&](Operand* k) {
                    auto* aIndex = calculate(Operator::ADD, DataType::I32, rowStart, k);
                    auto* bRow = calculate(Operator::MUL, DataType::I32, k, columns);
                    auto* bIndex = calculate(Operator::ADD, DataType::I32, bRow, col);
                    auto* a = read(base, offset(base, left, aIndex));
                    auto* b = read(base, offset(base, right, bIndex));
                    auto* product = scalarBinary(ASTOp::MUL, base, a, b);
                    auto* next = scalarBinary(ASTOp::ADD, base, read(base, sum), product);
                    insert(createStoreInst(base, next, sum));
                });
                auto* value = read(base, sum);
                insert(createStoreInst(base, value, offset(base, dest, index)));
            });
        }
        else
        {
            if (leftTensor && rightTensor) checkLength(leftLength, rightLength);
            if (!leftTensor) left = changeType(left, convert(node.lhs->attr.val.value.type), base);
            if (!rightTensor) right = changeType(right, convert(node.rhs->attr.val.value.type), base);
            forEach(count, [&](Operand* i) {
                auto* a = leftTensor ? read(base, offset(base, left, i)) : left;
                auto* b = rightTensor ? read(base, offset(base, right, i)) : right;
                auto* value = scalarBinary(node.op, base, a, b);  // 标量提升只需重复使用它的值。
                insert(createStoreInst(base, value, offset(base, dest, i)));
            });
        }
        result = dest;
        firstLength = length;
    }
}
