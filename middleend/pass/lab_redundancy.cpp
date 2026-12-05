#include "lab_optimizer.h"
#include <algorithm>
#include <deque>
#include <sstream>
namespace Lab
{
    // 可作 CSE 的纯指令：不含内存读取和函数调用，避免把有副作用的表达式合并。
    static bool pure(Instruction* i)
    {
        return dynamic_cast<ArithmeticInst*>(i) || dynamic_cast<IcmpInst*>(i) || dynamic_cast<FcmpInst*>(i) ||
               dynamic_cast<SI2FPInst*>(i) || dynamic_cast<FP2SIInst*>(i) || dynamic_cast<ZextInst*>(i) ||
               dynamic_cast<GEPInst*>(i);
    }
    // 序列化中去掉结果寄存器，只保留操作、类型和操作数作为表达式键。
    static std::string key(Instruction* i)
    {
        std::string s   = i->toString();
        auto        pos = s.find(" = ");
        return pos == std::string::npos ? s : s.substr(pos + 3);
    }
    void commonExpressions(Function& f)
    {
        Graph g(f);
        g.dominators();
        Replacements                    replacements;
        std::set<Instruction*>          remove;
        std::map<std::string, Operand*> available;
        std::function<void(Id)>         visit = [&](Id id) {
            std::vector<std::string> added;
            for (auto i : f.blocks.at(id)->insts)
            {
                uses(i, [&](Operand*& p) { p = resolve(p, replacements); });
                if (auto phi = dynamic_cast<PhiInst*>(i))
                {
                    // phi 自引用不影响结果；其余输入全相同时可以直接替换。
                    Operand* one  = nullptr;
                    bool     same = true;
                    for (auto [label, p] : phi->incomingVals)
                    {
                        p = resolve(p, replacements);
                        if (p == phi->res) continue;
                        if (!one)
                            one = p;
                        else if (one != p)
                            same = false;
                    }
                    if (one && same)
                    {
                        replacements[phi->res] = one;
                        remove.insert(i);
                    }
                    continue;
                }
                if (!pure(i)) continue;
                auto k = key(i);
                if (available.count(k))
                {
                    replacements[resultOf(i)] = available[k];
                    remove.insert(i);
                }
                else
                {
                    available[k] = resultOf(i);
                    added.push_back(k);
                }
            }
            for (Id child : g.children[id]) visit(child);
            // 离开支配树子树后撤销本块新增项，不能复用兄弟分支的计算结果。
            for (auto& k : added) available.erase(k);
        };
        if (!g.rpo.empty()) visit(g.rpo[0]);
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
    // 局部访存转发：同一块内，相同地址最近一次 store 的值可直接用于 load。
    // 遇到任意其他写入或函数调用就清空缓存，保守处理未知别名，绝不猜测调用无副作用。
    void localMemory(Function& f)
    {
        Replacements           replacements;
        std::set<Instruction*> remove;
        for (auto& [id, b] : f.blocks)
        {
            std::map<std::pair<DataType, Operand*>, Operand*> known;
            for (auto i : b->insts)
            {
                uses(i, [&](Operand*& p) { p = resolve(p, replacements); });
                if (auto st = dynamic_cast<StoreInst*>(i))
                {
                    known.clear();
                    known[{st->dt, st->ptr}] = st->val;
                }
                else if (auto ld = dynamic_cast<LoadInst*>(i))
                {
                    auto k = std::make_pair(ld->dt, ld->ptr);
                    if (known.count(k))
                    {
                        replacements[ld->res] = known[k];
                        remove.insert(ld);
                    }
                    else
                        known[k] = ld->res;
                }
                else if (dynamic_cast<CallInst*>(i))
                    known.clear();
            }
        }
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
    void loopInvariants(Function& f)
    {
        Graph g(f);
        g.dominators();
        // 尾块 -> 支配它的头块就是回边；沿前驱回溯得到自然循环。
        std::map<Id, std::set<Id>> loops;
        for (auto [tail, tos] : g.next)
            for (Id head : tos)
                if (g.dominates(head, tail))
                {
                    auto& loop = loops[head];
                    loop.insert(head);
                    std::vector<Id> work;
                    if (loop.insert(tail).second) work.push_back(tail);
                    while (!work.empty())
                    {
                        Id x = work.back();
                        work.pop_back();
                        for (Id p : g.prev[x])
                            if (loop.insert(p).second) work.push_back(p);
                    }
                }
        std::vector<std::pair<Id, std::set<Id>>> ordered(loops.begin(), loops.end());
        std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
            return a.second.size() < b.second.size();
        });
        for (auto& [head, loop] : ordered)
        {
            const auto&     loopNodes = loop;  // C++17 lambda 捕获普通引用变量。
            std::vector<Id> outside;
            for (Id p : g.prev[head])
                if (!loop.count(p)) outside.push_back(p);
            // 只在现成的单入口前置块外提；否则保留原程序，避免破坏 phi 的边。
            if (outside.size() != 1 || g.next[outside[0]].size() != 1) continue;
            Id                     pre = outside[0];
            std::map<Operand*, Id> defined;
            for (auto& [id, b] : f.blocks)
                for (auto i : b->insts)
                    if (auto r = resultOf(i)) defined[r] = id;
            bool changed = true;
            while (changed)
            {
                changed = false;
                for (Id id : loop)
                {
                    auto& insts = f.blocks.at(id)->insts;
                    for (auto it = insts.begin(); it != insts.end();)
                    {
                        auto i    = *it;
                        bool safe = pure(i);
                        // 循环可能执行零次。除法、取模、float->int 不能提前产生异常/poison。
                        if (i->opcode == ME::Operator::DIV || i->opcode == ME::Operator::MOD ||
                            dynamic_cast<FP2SIInst*>(i))
                            safe = false;
                        bool invariant = safe;
                        if (safe)
                            uses(i, [&](Operand*& p) {
                                if (defined.count(p) && loopNodes.count(defined[p])) invariant = false;
                            });
                        if (!invariant)
                        {
                            ++it;
                            continue;
                        }
                        auto& target = f.blocks.at(pre)->insts;
                        target.insert(target.end() - 1, i);
                        defined[resultOf(i)] = pre;
                        it                   = insts.erase(it);
                        changed              = true;
                    }
                }
            }
        }
    }
}  // namespace Lab
