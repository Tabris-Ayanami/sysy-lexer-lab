#include "lab_optimizer.h"

namespace Lab
{
    // 两个问题要分开判断。例如 x/y 的结果只依赖形参，但 y 可能是 0，
    // 所以可以复用一次已经完成的调用，却不能在零次循环前凭空多执行一次。
    static bool checkFunction(Function& f, const Effects& effects, bool& safe)
    {
        safe = true;
        for (auto& [id, block] : f.blocks)
        {
            for (Instruction* inst : block->insts)
            {
                // 只分析 mem2reg 后完全依赖参数和常量的函数。
                if (dynamic_cast<LoadInst*>(inst) || dynamic_cast<StoreInst*>(inst) ||
                    dynamic_cast<AllocaInst*>(inst)) return false;
                if (auto call = dynamic_cast<CallInst*>(inst))
                {
                    // 外部函数、输入输出、递归调用都不能凭名字假定为纯函数。
                    if (!effects.pure.count(call->funcName)) return false;
                    if (!effects.safe.count(call->funcName)) safe = false;
                }
                if (inst->opcode == ME::Operator::DIV || inst->opcode == ME::Operator::MOD ||
                    dynamic_cast<FP2SIInst*>(inst)) safe = false;
            }
        }

        // 无环图的逆后序一定是拓扑序。遇到向前面节点跳转的边，
        // 说明函数可能循环不止，不把它移到本来不会执行的位置。
        Graph graph(f);
        std::set<Id> visited;
        for (Id id : graph.rpo)
        {
            visited.insert(id);
            for (Id next : graph.next[id])
                if (visited.count(next)) safe = false;
        }
        return true;
    }

    // 先识别叶子函数，再识别只调用已知纯函数的函数，直到一轮没有新发现。
    Effects::Effects(Module& module)
    {
        for (auto var : module.globalVars)
        {
            size_t count = 1;
            for (int dim : var->initList.arrayDims) count *= dim;
            globalSizes[getGlobalOperand(var->name)] = count;
        }
        bool changed = true;
        while (changed)
        {
            changed = false;
            for (Function* f : module.functions)
            {
                const auto& name = f->funcDef->funcName;
                if (pure.count(name)) continue;
                bool canMove;
                if (!checkFunction(*f, *this, canMove)) continue;
                pure.insert(name);
                if (canMove) safe.insert(name);
                changed = true;
            }
        }
    }

    // 本工程把多维下标换算为一维元素偏移。只识别这种单下标的 GEP。
    // 不认识的地址保留原寄存器，后续只能用完全相同的指针匹配。
    Addresses::Addresses(Function& f, const Effects& effects) : sizes(effects.globalSizes)
    {
        std::map<std::pair<Operand*, Operand*>, Operand*> first;
        for (auto& [id, block] : f.blocks)
        {
            for (Instruction* inst : block->insts)
            {
                if (auto slot = dynamic_cast<AllocaInst*>(inst))
                {
                    if (slot->count) continue;
                    size_t count = 1;
                    for (int dim : slot->dims) count *= dim;
                    sizes[slot->res] = count;
                }
                auto gep = dynamic_cast<GEPInst*>(inst);
                if (!gep || !gep->dims.empty() || gep->idxs.size() != 1) continue;
                if (gep->dt != DataType::I32 && gep->dt != DataType::F32) continue;
                auto index = gep->idxs.front();
                // int 和 float 元素都是四字节。两条分支各算一次 a[i] 时，
                // 它们的寄存器可以不同，但查表要能找到同一个内存位置。
                auto key = std::make_pair(gep->basePtr, index);
                if (!first.count(key)) first[key] = gep->res;
                representative[gep->res] = first[key];
                base[gep->res] = gep->basePtr;
                if (auto offset = dynamic_cast<ImmeI32Operand*>(index))
                    offsets[gep->res] = offset->value;
            }
        }
    }

    // 代表地址只用作表的键，绝不把兄弟分支中的地址寄存器写进 IR。
    Operand* Addresses::key(Operand* p) const
    {
        return representative.count(p) ? representative.at(p) : p;
    }

    // 只有能证明不重叠才返回 false。尤其不能假定两个不同的形参指向不同数组。
    bool Addresses::mayAlias(Operand* a, Operand* b) const
    {
        Operand* left = base.count(a) ? base.at(a) : a;
        Operand* right = base.count(b) ? base.at(b) : b;
        if (left != right) return !sizes.count(left) || !sizes.count(right);
        if (offsets.count(a) && offsets.count(b)) return offsets.at(a) == offsets.at(b);
        return true;
    }

    // 只有已知对象内部的地址才允许无条件提前读取。参数数组长度、动态下标都未知。
    bool Addresses::inBounds(Operand* p) const
    {
        if (sizes.count(p)) return sizes.at(p) > 0;
        if (!offsets.count(p)) return false;
        auto object = base.at(p);
        int offset = offsets.at(p);
        return sizes.count(object) && offset >= 0 && size_t(offset) < sizes.at(object);
    }
}  // namespace Lab
