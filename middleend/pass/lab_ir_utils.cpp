#include "lab_optimizer.h"
#include <algorithm>
#include <deque>
#include <iostream>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <middleend/visitor/printer/module_printer.h>
namespace Lab
{
    // 返回指令定义的寄存器。例如 %r = add i32 %a, %b 定义 %r，store 没有结果。
    Operand* resultOf(Instruction* i)
    {
        if (auto x = dynamic_cast<LoadInst*>(i)) return x->res;
        if (auto x = dynamic_cast<ArithmeticInst*>(i)) return x->res;
        if (auto x = dynamic_cast<IcmpInst*>(i)) return x->res;
        if (auto x = dynamic_cast<FcmpInst*>(i)) return x->res;
        if (auto x = dynamic_cast<AllocaInst*>(i)) return x->res;
        if (auto x = dynamic_cast<CallInst*>(i)) return x->res;
        if (auto x = dynamic_cast<GEPInst*>(i)) return x->res;
        if (auto x = dynamic_cast<SI2FPInst*>(i)) return x->dest;
        if (auto x = dynamic_cast<FP2SIInst*>(i)) return x->dest;
        if (auto x = dynamic_cast<ZextInst*>(i)) return x->dest;
        if (auto x = dynamic_cast<PhiInst*>(i)) return x->res;
        return nullptr;
    }
    // 这里只访问数据操作数；label 不是变量，不参与替换或活跃性传播。
    void uses(Instruction* i, const std::function<void(Operand*&)>& action)
    {
        if (auto x = dynamic_cast<LoadInst*>(i))
            action(x->ptr);
        else if (auto x = dynamic_cast<StoreInst*>(i))
        {
            action(x->ptr);
            action(x->val);
        }
        else if (auto x = dynamic_cast<ArithmeticInst*>(i))
        {
            action(x->lhs);
            action(x->rhs);
        }
        else if (auto x = dynamic_cast<IcmpInst*>(i))
        {
            action(x->lhs);
            action(x->rhs);
        }
        else if (auto x = dynamic_cast<FcmpInst*>(i))
        {
            action(x->lhs);
            action(x->rhs);
        }
        else if (auto x = dynamic_cast<AllocaInst*>(i))
        {
            if (x->count) action(x->count);
        }
        else if (auto x = dynamic_cast<BrCondInst*>(i))
            action(x->cond);
        else if (auto x = dynamic_cast<CallInst*>(i))
        {
            for (auto& a : x->args) action(a.second);
        }
        else if (auto x = dynamic_cast<RetInst*>(i))
        {
            if (x->res) action(x->res);
        }
        else if (auto x = dynamic_cast<GEPInst*>(i))
        {
            action(x->basePtr);
            for (auto& a : x->idxs) action(a);
        }
        else if (auto x = dynamic_cast<SI2FPInst*>(i))
            action(x->src);
        else if (auto x = dynamic_cast<FP2SIInst*>(i))
            action(x->src);
        else if (auto x = dynamic_cast<ZextInst*>(i))
            action(x->src);
        else if (auto x = dynamic_cast<PhiInst*>(i))
        {
            for (auto& a : x->incomingVals) action(a.second);
        }
    }
    // 沿替换表找到最终值。例如 r3 → r2 → 7，返回 7 并缩短路径。
    Operand* resolve(Operand* p, Replacements& map)
    {
        std::vector<Operand*> path;
        while (map.count(p) && map[p] != p)
        {
            path.push_back(p);
            p = map[p];
        }
        for (auto q : path) map[q] = p;  // 路径压缩：长替换链只走一次。
        return p;
    }
    // 只改使用位置，保留指令左侧的定义。引用参数允许直接改写原操作数。
    void replaceUses(Function& f, Replacements& map)
    {
        for (auto& [id, b] : f.blocks)
            for (auto i : b->insts) uses(i, [&](Operand*& v) { v = resolve(v, map); });
    }
    // removed 中的指令已经不再被引用。按原顺序保留其他指令。
    void eraseInstructions(Function& function, const std::set<Instruction*>& removed)
    {
        if (removed.empty()) return;
        for (auto& [id, block] : function.blocks)
        {
            std::deque<Instruction*> kept;
            for (Instruction* inst : block->insts)
            {
                if (removed.count(inst)) delete inst;
                else kept.push_back(inst);
            }
            block->insts.swap(kept);
        }
    }

    // 调用即使没有使用返回值也可能产生输出，必须保留。
    bool removable(Instruction* i) { return resultOf(i) && !dynamic_cast<CallInst*>(i); }
    // 从各块末尾的跳转建立双向邻接表，再从入口找出可达块。
    Graph::Graph(Function& f)
    {
        for (auto& [id, b] : f.blocks)
        {
            // 即便没有相邻块也建立空集合，便于统一遍历。
            next[id];
            prev[id];
            if (b->insts.empty()) continue;
            auto term = b->insts.back();
            auto edge = [&, id = id](Operand* target) {
                Id to = static_cast<LabelOperand*>(target)->lnum;
                if (f.blocks.count(to))
                {
                    next[id].insert(to);
                    prev[to].insert(id);
                }
            };
            if (auto x = dynamic_cast<BrUncondInst*>(term)) edge(x->target);
            if (auto x = dynamic_cast<BrCondInst*>(term))
            {
                edge(x->trueTar);
                edge(x->falseTar);
            }
        }
        if (f.blocks.empty()) return;
        // 先递归后继再记录自己，最后反转，便得到逆后序。
        std::set<Id>            seen;
        std::function<void(Id)> dfs = [&](Id id) {
            if (!seen.insert(id).second) return;
            for (auto to : next[id]) dfs(to);
            rpo.push_back(id);
        };
        dfs(f.blocks.begin()->first);
        std::reverse(rpo.begin(), rpo.end());
    }
    // 按逆后序迭代 idom：两个前驱的共同支配者，用沿父链相交的方法求出。
    // 例如入口分成左右两支再汇合，汇合块的直接支配者就是入口。
    void Graph::dominators()
    {
        if (rpo.empty()) return;
        std::map<Id, size_t> order;
        for (size_t i = 0; i < rpo.size(); ++i) order[rpo[i]] = i;
        Id entry       = rpo[0];
        idom[entry]    = entry;
        // 沿两条父链上移，每次移动逆后序编号较大的节点，直到相遇。
        auto intersect = [&](Id a, Id b) {
            while (a != b)
            {
                while (order[a] > order[b]) a = idom[a];
                while (order[b] > order[a]) b = idom[b];
            }
            return a;
        };
        // 回边上的前驱可能还没有 idom，先用已知前驱估算，再反复修正。
        bool changed = true;
        while (changed)
        {
            changed = false;
            for (size_t k = 1; k < rpo.size(); ++k)
            {
                Id   b = rpo[k], candidate = 0;
                bool found = false;
                for (Id p : prev[b])
                    if (idom.count(p))
                    {
                        candidate = found ? intersect(candidate, p) : p;
                        found     = true;
                    }
                if (found && (!idom.count(b) || idom[b] != candidate))
                {
                    idom[b] = candidate;
                    changed = true;
                }
            }
        }
        // 把“孩子指向父亲”反过来，供变量重命名时从根向下遍历。
        for (auto [b, p] : idom)
            if (b != p) children[p].insert(b);
        // 汇合点 b 是每个前驱向上到 idom[b] 之前各节点的支配边界。
        for (Id b : rpo)
            if (prev[b].size() >= 2)
                for (Id p : prev[b])
                {
                    while (p != idom[b])
                    {
                        frontier[p].insert(b);
                        if (p == idom[p]) break;
                        p = idom[p];
                    }
                }
    }
    // 沿 b 的父链寻找 a。每个基本块也支配自己。
    bool Graph::dominates(Id a, Id b) const
    {
        if (!idom.count(b)) return false;
        while (b != a && idom.at(b) != b) b = idom.at(b);
        return a == b;
    }
    // 先截断 ret/br 后的指令，再做入口可达性，最后同步清理 phi 的前驱。
    void cleanup(Function& f)
    {
        for (auto& [id, b] : f.blocks)
        {
            bool                     ended = false;
            std::deque<Instruction*> keep;
            for (auto i : b->insts)
            {
                if (ended)
                    delete i;
                else
                {
                    keep.push_back(i);
                    ended = i->isTerminator();
                }
            }
            b->insts.swap(keep);
        }
        // 必须先截断终结指令后的内容，否则可能把无效跳转当作边。
        Graph        g(f);
        std::set<Id> reachable(g.rpo.begin(), g.rpo.end());
        for (auto it = f.blocks.begin(); it != f.blocks.end();)
        {
            if (!reachable.count(it->first))
            {
                delete it->second;
                it = f.blocks.erase(it);
            }
            else
                ++it;
        }
        // 删除块后重新计算前驱，避免 phi 引用已经消失的边。
        Graph clean(f);
        for (auto& [id, b] : f.blocks)
            for (auto i : b->insts)
                if (auto p = dynamic_cast<PhiInst*>(i))
                {
                    for (auto it = p->incomingVals.begin(); it != p->incomingVals.end();)
                    {
                        Id from = static_cast<LabelOperand*>(it->first)->lnum;
                        if (!clean.prev[id].count(from))
                            it = p->incomingVals.erase(it);
                        else
                            ++it;
                    }
                }
    }
    // 从有副作用的指令反向标记依赖；连“互相引用但无人使用”的 phi 环也能删除。
    void deadCode(Function& f)
    {
        std::map<Operand*, Instruction*> defs;
        std::set<Instruction*>           live;
        std::deque<Instruction*>         work;
        // 先登记每个结果来自哪条指令，把写内存、调用、分支和返回作为起点。
        for (auto& [id, b] : f.blocks)
            for (auto i : b->insts)
            {
                if (auto r = resultOf(i)) defs[r] = i;
                if (!removable(i))
                {
                    live.insert(i);
                    work.push_back(i);
                }
            }
        // 例如 return r2 需要保留 r2 的定义，再继续保留计算 r2 的输入。
        while (!work.empty())
        {
            auto i = work.front();
            work.pop_front();
            uses(i, [&](Operand*& v) {
                if (defs.count(v) && live.insert(defs[v]).second) work.push_back(defs[v]);
            });
        }
        std::set<Instruction*> removed;
        for (auto& [result, inst] : defs)
        {
            if (!live.count(inst)) removed.insert(inst);
        }
        eraseInstructions(f, removed);
    }
    // 优化总入口。先构造 SSA，再传播常量和消除冗余，最后处理循环。
    void optimize(Module& m)
    {
        // 设置 LAB_DUMP_DIR 后保留每阶段完整 IR，答辩可以逐步展示，而非只看最终结果。
        const char*   directory = std::getenv("LAB_DUMP_DIR");
        std::ofstream stats;
        if (directory)
        {
            std::filesystem::create_directories(directory);
            stats.open(std::string(directory) + "/stats.csv");
            stats << "stage,blocks,instructions,alloca,load,store,phi\n";
        }
        // 仅在演示时输出快照，记录静态指令数量，不能据此直接推算耗时。
        auto snapshot = [&](const std::string& name) {
            if (!directory) return;
            std::ofstream file(std::string(directory) + "/" + name + ".ll");
            ME::IRPrinter printer;
            printer.visit(m, file);
            size_t blocks = 0, total = 0, alloca = 0, load = 0, store = 0, phi = 0;
            for (auto f : m.functions)
                for (auto& [id, b] : f->blocks)
                {
                    ++blocks;
                    total += b->insts.size();
                    for (auto i : b->insts)
                    {
                        alloca += dynamic_cast<AllocaInst*>(i) != nullptr;
                        load += dynamic_cast<LoadInst*>(i) != nullptr;
                        store += dynamic_cast<StoreInst*>(i) != nullptr;
                        phi += dynamic_cast<PhiInst*>(i) != nullptr;
                    }
                }
            stats << name << ',' << blocks << ',' << total << ',' << alloca << ',' << load << ',' << store << ',' << phi
                  << '\n';
        };
        // 每个阶段对模块内的所有函数运行同一种优化，再统一保存结果。
        auto stage = [&](const std::string& name, std::function<void(Function&)> pass) {
            LabFunctionPass current(pass);
            current.runOnModule(m);
            snapshot(name);
        };
        snapshot("00_before");
        stage("01_cfg_cleanup", cleanup);
        stage("02_mem2reg", mem2reg);
        // 参数已经提升为 SSA 值，递归调用的实参可以直接作为循环回边的输入。
        stage("02a_tco", tailRecursion);
        Effects effects(m);
        // 常量传播可能使分支消失，清理后又能发现新的相同表达式。
        for (int round = 0; round < 2; ++round)
        {
            std::string prefix = round == 0 ? "03" : "04";
            // 先处理同一块内的重复访问，再检查跨越分支和回边的访问。
            stage(prefix + "a_memory", [&](Function& f) { localMemory(f, effects); });
            stage(prefix + "a_memory_global", [&](Function& f) { globalMemory(f, effects); });
            stage(prefix + "b_sccp", sccp);
            stage(prefix + "c_cleanup", cleanup);
            stage(prefix + "d_cse", commonExpressions);
            stage(prefix + "e_dce", deadCode);
        }
        stage("05_licm", [&](Function& f) { loopInvariants(f, effects); });
        stage("06_cse", commonExpressions);
        stage("07_dce", deadCode);
        stage("08_final", cleanup);
    }
}  // namespace Lab
