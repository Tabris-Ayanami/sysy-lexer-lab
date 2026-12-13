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
    // 公共子表达式消除。只有之前的计算一定执行过，才能复用其结果。
    void commonExpressions(Function& f)
    {
        Graph g(f);
        g.dominators();
        Replacements                    replacements;
        std::set<Instruction*>          remove;
        std::map<std::string, Operand*> available;
        std::function<void(Id)>         visit = [&](Id id) {
            // 记录当前块新增的表达式，返回父节点时要撤销。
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
                // 例如先算 r1=a+b，之后再算 r2=a+b，可把 r2 的使用替换为 r1。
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
        eraseInstructions(f, remove);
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
                    // 不同地址也可能指向同一片内存，所以写入后只记住刚写的值。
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
                        // 第一次读取记下结果，后续相同类型、相同地址的读取可直接复用。
                        known[k] = ld->res;
                }
                else if (dynamic_cast<CallInst*>(i))
                    known.clear();
            }
        }
        replaceUses(f, replacements);
        eraseInstructions(f, remove);
    }

    using Loop = std::set<Id>;
    using Definitions = std::map<Operand*, Id>;

    // 若 head 支配 tail，tail 到 head 的边就是回边。
    // 从尾块逆向搜索直到头块，同一循环头的多条回边合并到一个集合。
    static std::map<Id, Loop> findLoops(Graph& graph)
    {
        std::map<Id, Loop> loops;
        for (const auto& [tail, successors] : graph.next)
        {
            for (Id head : successors)
            {
                if (!graph.dominates(head, tail)) continue;
                Loop& loop = loops[head];
                loop.insert(head);  // 提前标记头块，搜索就不会越过它进入循环外。
                std::vector<Id> work;
                if (loop.insert(tail).second) work.push_back(tail);
                while (!work.empty())
                {
                    Id block = work.back();
                    work.pop_back();
                    for (Id predecessor : graph.prev[block])
                    {
                        if (loop.insert(predecessor).second) work.push_back(predecessor);
                    }
                }
            }
        }
        return loops;
    }

    // 循环可能执行零次，因此先排除有副作用或提前执行可能出错的指令。
    // 参数和常量没有块内定义，其余输入必须全部来自循环外。
    static bool canHoist(Instruction* inst, const Loop& loop, const Definitions& defined)
    {
        if (!pure(inst)) return false;
        if (inst->opcode == ME::Operator::DIV || inst->opcode == ME::Operator::MOD) return false;
        if (dynamic_cast<FP2SIInst*>(inst)) return false;

        bool invariant = true;
        uses(inst, [&](Operand*& input) {
            auto definition = defined.find(input);
            if (definition != defined.end() && loop.count(definition->second)) invariant = false;
        });
        return invariant;
    }

    // 扫描一次循环，返回是否移动过指令。移动后立即更新定义位置。
    static bool hoistOnce(Function& function, const Loop& loop, Id preheader, Definitions& defined)
    {
        bool changed = false;
        auto& target = function.blocks.at(preheader)->insts;
        for (Id block : loop)
        {
            auto& instructions = function.blocks.at(block)->insts;
            for (auto it = instructions.begin(); it != instructions.end();)
            {
                Instruction* inst = *it;
                if (!canHoist(inst, loop, defined))
                {
                    ++it;
                    continue;
                }
                // 前置块以跳转结束，新指令必须插到跳转之前。
                target.insert(target.end() - 1, inst);
                defined[resultOf(inst)] = preheader;
                it = instructions.erase(it);
                changed = true;
            }
        }
        return changed;
    }

    // 循环不变量外提。例如 a、b 循环内不变，可以提前计算 a*b+a。
    void loopInvariants(Function& function)
    {
        Graph graph(function);
        graph.dominators();
        auto loops = findLoops(graph);
        if (loops.empty()) return;

        // 整个函数只建一次定义表，处理嵌套循环时沿用更新后的结果。
        Definitions defined;
        for (auto& [id, block] : function.blocks)
        {
            for (Instruction* inst : block->insts)
            {
                if (Operand* result = resultOf(inst)) defined[result] = id;
            }
        }

        // 先处理内层。只排序循环头编号，避免复制整套基本块集合。
        std::vector<Id> heads;
        for (const auto& item : loops) heads.push_back(item.first);
        std::sort(heads.begin(), heads.end(), [&](Id left, Id right) {
            return loops.at(left).size() < loops.at(right).size();
        });
        for (Id head : heads)
        {
            const Loop& loop = loops.at(head);
            std::vector<Id> outside;
            for (Id predecessor : graph.prev[head])
            {
                if (!loop.count(predecessor)) outside.push_back(predecessor);
            }
            // 只使用已有的唯一前置块，且它不能跳到其他地方。
            if (outside.size() != 1 || graph.next[outside.front()].size() != 1) continue;
            while (hoistOnce(function, loop, outside.front(), defined))
            {
                // 乘法移出后，依赖它的加法也可能变成循环不变量。
            }
        }
    }
}  // namespace Lab
