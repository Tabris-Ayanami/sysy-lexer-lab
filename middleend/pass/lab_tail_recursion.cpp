#include "lab_optimizer.h"

namespace Lab
{
    // 只认直接尾递归。return f(n-1) 可以改，return 1+f(n-1) 还有加法要做，必须保留。
    // 对于 void 函数，调用结果和返回值都是空指针，同样可以匹配。
    static CallInst* tailCall(Block& block, const FuncDefInst& def)
    {
        auto& code = block.insts;
        if (code.size() < 2) return nullptr;
        auto ret = dynamic_cast<RetInst*>(code.back());
        auto call = dynamic_cast<CallInst*>(code[code.size() - 2]);
        if (!ret || !call || call->funcName != def.funcName) return nullptr;
        if (call->retType != ret->rt || call->res != ret->res) return nullptr;
        if (call->args.size() != def.argRegs.size()) return nullptr;
        return call;
    }

    // 原入口仍然只执行一次。把原来的计算挪到新块，它就是每轮都要经过的循环头。
    static Block* splitEntry(Function& f)
    {
        Block* entry = f.blocks.begin()->second;
        Block* head = f.createBlock();
        head->insts.swap(entry->insts);
        entry->insert(new BrUncondInst(getLabelOperand(head->blockId)));

        // 原来从入口跳到后继，现在从循环头跳过去。后继的 phi 也要改前驱标签。
        auto oldLabel = getLabelOperand(entry->blockId);
        auto newLabel = getLabelOperand(head->blockId);
        for (auto& [id, block] : f.blocks)
        {
            for (Instruction* inst : block->insts)
            {
                auto phi = dynamic_cast<PhiInst*>(inst);
                if (!phi || !phi->incomingVals.count(oldLabel)) continue;
                phi->addIncoming(phi->incomingVals.at(oldLabel), newLabel);
                phi->incomingVals.erase(oldLabel);
            }
        }
        return head;
    }

    // 以 sum(n, s) 为例，首次从入口取形参 n、s，之后从回边取 n-1、s+n。
    void tailRecursion(Function& f)
    {
        bool found = false;
        for (auto& [id, block] : f.blocks)
        {
            if (tailCall(*block, *f.funcDef)) found = true;
            // 局部数组可能被传给下一层递归，复用栈帧就会覆盖上一层的数据。
            // mem2reg 后仍有栈分配时，保留原调用。
            for (Instruction* inst : block->insts)
                if (dynamic_cast<AllocaInst*>(inst)) return;
        }
        if (!found) return;

        Block* head = splitEntry(f);
        auto entryLabel = getLabelOperand(f.blocks.begin()->first);
        Replacements parameters;
        std::vector<PhiInst*> phis;
        for (auto [type, arg] : f.funcDef->argRegs)
        {
            auto current = getRegOperand(f.getNewRegId());
            auto phi = new PhiInst(type, current);
            phi->addIncoming(arg, entryLabel);
            phis.push_back(phi);
            parameters[arg] = current;
        }

        // 先改原函数体，再插入 phi。反过来会把 phi 的首次输入也替换成它自己。
        replaceUses(f, parameters);
        for (auto phi : phis) head->insertFront(phi);
        for (auto& [id, block] : f.blocks)
        {
            auto call = tailCall(*block, *f.funcDef);
            if (!call) continue;
            // 同一条回边的所有实参都取自本轮，f(b,a) 交换参数时不会互相覆盖。
            for (size_t i = 0; i < phis.size(); ++i)
                phis[i]->addIncoming(call->args[i].second, getLabelOperand(id));

            // 去掉末尾的 ret 和 call，保留它们之前计算实参的所有指令。
            delete block->insts.back();
            block->insts.pop_back();
            delete call;
            block->insts.pop_back();
            block->insert(new BrUncondInst(getLabelOperand(head->blockId)));
        }
    }
}  // namespace Lab
