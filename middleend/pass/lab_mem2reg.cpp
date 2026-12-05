#include "lab_optimizer.h"
#include <deque>
namespace Lab
{
    // 未初始化的局部值用 LLVM undef 表示，不能凭空说它在源码中等于 0。
    class Undefined final : public Operand
    {
      public:
        Undefined() : Operand(OperandType::UNKNOWN) {}
        std::string toString() const override { return "undef"; }
        size_t      getRegNum() const override { return 0; }
    };
    static Operand* undefinedValue()
    {
        static Undefined value;
        return &value;
    }
    void mem2reg(Function& f)
    {
        if (f.blocks.empty()) return;
        struct Slot
        {
            AllocaInst*  inst;
            std::set<Id> useBlocks, defBlocks;
            bool         load = false, escape = false;
        };
        std::map<Operand*, Slot> slots;
        for (auto i : f.blocks.begin()->second->insts)
            if (auto a = dynamic_cast<AllocaInst*>(i))
                if (a->dims.empty() && !a->count) slots.emplace(a->res, Slot{a, {}, {}, false, false});
        // 只有地址不逃逸且只被直接 load/store 的标量可提升；数组和指针算术保持原样。
        for (auto& [id, b] : f.blocks)
            for (auto i : b->insts)
                uses(i, [&, id = id](Operand*& p) {
                    if (!slots.count(p)) return;
                    auto& s = slots.at(p);
                    s.useBlocks.insert(id);
                    if (auto l = dynamic_cast<LoadInst*>(i); l && l->ptr == p)
                        s.load = true;
                    else if (auto st = dynamic_cast<StoreInst*>(i); st && st->ptr == p && st->val != p)
                        s.defBlocks.insert(id);
                    else
                        s.escape = true;
                });
        for (auto it = slots.begin(); it != slots.end();)
        {
            if (it->second.escape)
                it = slots.erase(it);
            else
                ++it;
        }
        Replacements           replacements;
        std::set<Instruction*> remove;
        std::set<Operand*>     local;
        for (auto& [p, s] : slots)
            if (!s.load || s.useBlocks.size() <= 1) local.insert(p);
        // 简单 mem2reg：一次线性扫描记住最近一次 store，不为每个 load 重扫整函数。
        for (auto& [id, b] : f.blocks)
        {
            std::map<Operand*, Operand*> latest;
            for (auto i : b->insts)
            {
                uses(i, [&](Operand*& v) { v = resolve(v, replacements); });
                if (auto st = dynamic_cast<StoreInst*>(i); st && local.count(st->ptr))
                {
                    latest[st->ptr] = st->val;
                    remove.insert(i);
                }
                else if (auto l = dynamic_cast<LoadInst*>(i); l && local.count(l->ptr))
                {
                    replacements[l->res] = latest.count(l->ptr) ? latest[l->ptr] : undefinedValue();
                    remove.insert(i);
                }
            }
        }
        for (auto p : local)
        {
            remove.insert(slots[p].inst);
            slots.erase(p);
        }
        Graph g(f);
        g.dominators();
        std::map<PhiInst*, Operand*> phiSlot;
        // 在“定义块的迭代支配边界”放 phi；新 phi 也算定义，因此继续扩展工作表。
        for (auto& [p, s] : slots)
        {
            std::deque<Id> work(s.defBlocks.begin(), s.defBlocks.end());
            std::set<Id>   placed, queued = s.defBlocks;
            while (!work.empty())
            {
                Id x = work.front();
                work.pop_front();
                for (Id y : g.frontier[x])
                    if (placed.insert(y).second)
                    {
                        auto phi = new PhiInst(s.inst->dt, getRegOperand(f.getNewRegId()));
                        f.blocks.at(y)->insts.push_front(phi);
                        phiSlot[phi] = p;
                        if (queued.insert(y).second) work.push_back(y);
                    }
            }
            remove.insert(s.inst);
        }
        std::map<Operand*, std::vector<Operand*>> stack;
        for (auto& [p, s] : slots) stack[p].push_back(undefinedValue());
        // 沿支配树重命名：进入块压入新定义，离开块恢复，兄弟分支不会串值。
        std::function<void(Id)> rename = [&](Id id) {
            std::map<Operand*, size_t> pushed;
            for (auto i : f.blocks.at(id)->insts)
            {
                if (auto phi = dynamic_cast<PhiInst*>(i); phi && phiSlot.count(phi))
                {
                    auto p = phiSlot[phi];
                    stack[p].push_back(phi->res);
                    ++pushed[p];
                    continue;
                }
                uses(i, [&](Operand*& v) { v = resolve(v, replacements); });
                if (auto st = dynamic_cast<StoreInst*>(i); st && slots.count(st->ptr))
                {
                    stack[st->ptr].push_back(st->val);
                    ++pushed[st->ptr];
                    remove.insert(st);
                }
                else if (auto l = dynamic_cast<LoadInst*>(i); l && slots.count(l->ptr))
                {
                    replacements[l->res] = resolve(stack[l->ptr].back(), replacements);
                    remove.insert(l);
                }
            }
            for (Id to : g.next[id])
                for (auto i : f.blocks.at(to)->insts)
                {
                    auto phi = dynamic_cast<PhiInst*>(i);
                    if (phi && phiSlot.count(phi))
                        phi->addIncoming(resolve(stack[phiSlot[phi]].back(), replacements), getLabelOperand(id));
                }
            for (Id child : g.children[id]) rename(child);
            for (auto [p, n] : pushed)
                while (n--) stack[p].pop_back();
        };
        if (!g.rpo.empty()) rename(g.rpo[0]);
        replaceUses(f, replacements);
        for (auto& [id, b] : f.blocks)
        {
            std::deque<Instruction*> keep;
            for (auto i : b->insts)
            {
                if (remove.count(i))
                    delete i;
                else
                    keep.push_back(i);
            }
            b->insts.swap(keep);
        }
    }
}  // namespace Lab
