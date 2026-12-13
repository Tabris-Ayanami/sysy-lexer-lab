// 在工程根目录 make 后单独编译本测试，链接 obj 下除 main.o 外的工程对象。
// 只检查 IR 结构，不依赖未初始化变量的运行结果。
#include <middleend/pass/lab_optimizer.h>
#include <cassert>

using namespace ME;

int main()
{
    Function function(new FuncDefInst(DataType::I32, "backedge"));
    Block* entry = function.createBlock();
    Block* loop = function.createBlock();
    Block* exitBlock = function.createBlock();
    Operand* address = getRegOperand(function.getNewRegId());
    Operand* previous = getRegOperand(function.getNewRegId());
    Operand* seven = getImmeI32Operand(7);

    // 入口只分配空间。第一次进入循环时没有旧值，后续迭代的旧值为 7。
    entry->insert(new AllocaInst(DataType::I32, address));
    entry->insert(new BrUncondInst(getLabelOperand(loop->blockId)));
    // 第一次继续，第二次退出。退出时应返回上一轮写入的 7。
    auto first = new PhiInst(DataType::I1, getRegOperand(function.getNewRegId()));
    first->addIncoming(getImmeI32Operand(1), getLabelOperand(entry->blockId));
    first->addIncoming(getImmeI32Operand(0), getLabelOperand(loop->blockId));
    loop->insert(first);
    loop->insert(new LoadInst(DataType::I32, address, previous));
    loop->insert(new StoreInst(DataType::I32, seven, address));
    loop->insert(new BrCondInst(first->res, getLabelOperand(loop->blockId),
                                getLabelOperand(exitBlock->blockId)));
    auto result = new RetInst(DataType::I32, previous);
    exitBlock->insert(result);

    // 虽然所有读写都在同一块，但旧值必须按入边选择。
    Lab::mem2reg(function);
    PhiInst* phi = nullptr;
    for (Instruction* inst : loop->insts)
    {
        auto candidate = dynamic_cast<PhiInst*>(inst);
        if (candidate && candidate != first) phi = candidate;
    }
    assert(phi && phi->incomingVals.size() == 2);
    assert(phi->incomingVals.at(getLabelOperand(entry->blockId))->toString() == "undef");
    assert(phi->incomingVals.at(getLabelOperand(loop->blockId)) == seven);
    assert(result->res == phi->res);
}
