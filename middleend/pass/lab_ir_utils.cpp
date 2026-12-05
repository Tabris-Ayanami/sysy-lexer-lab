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
    void replaceUses(Function& f, Replacements& map)
    {
        for (auto& [id, b] : f.blocks)
            for (auto i : b->insts) uses(i, [&](Operand*& v) { v = resolve(v, map); });
    }
    bool removable(Instruction* i) { return resultOf(i) && !dynamic_cast<CallInst*>(i); }
    Graph::Graph(Function& f)
    {
        for (auto& [id, b] : f.blocks)
        {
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
    // 无需为每个块保存一整套支配集合，结构比 Lengauer-Tarjan 更适合答辩解释。
    void Graph::dominators()
    {
        if (rpo.empty()) return;
        std::map<Id, size_t> order;
        for (size_t i = 0; i < rpo.size(); ++i) order[rpo[i]] = i;
        Id entry       = rpo[0];
        idom[entry]    = entry;
        auto intersect = [&](Id a, Id b) {
            while (a != b)
            {
                while (order[a] > order[b]) a = idom[a];
                while (order[b] > order[a]) b = idom[b];
            }
            return a;
        };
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
        while (!work.empty())
        {
            auto i = work.front();
            work.pop_front();
            uses(i, [&](Operand*& v) {
                if (defs.count(v) && live.insert(defs[v]).second) work.push_back(defs[v]);
            });
        }
        for (auto& [id, b] : f.blocks)
        {
            std::deque<Instruction*> keep;
            for (auto i : b->insts)
            {
                if (live.count(i))
                    keep.push_back(i);
                else
                    delete i;
            }
            b->insts.swap(keep);
        }
    }
    // 每轮可能产生新的常量/死块，所以做两轮轻量清理；算法内部均迭代到不动点。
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
        auto stage = [&](const std::string& name, void (*pass)(Function&)) {
            LabFunctionPass current(pass);
            current.runOnModule(m);
            snapshot(name);
        };
        snapshot("00_before");
        stage("01_cfg_cleanup", cleanup);
        stage("02_mem2reg", mem2reg);
        for (int round = 0; round < 2; ++round)
        {
            std::string prefix = round == 0 ? "03" : "04";
            stage(prefix + "a_memory", localMemory);
            stage(prefix + "b_sccp", sccp);
            stage(prefix + "c_cleanup", cleanup);
            stage(prefix + "d_cse", commonExpressions);
            stage(prefix + "e_dce", deadCode);
        }
        stage("05_licm", loopInvariants);
        stage("06_cse", commonExpressions);
        stage("07_dce", deadCode);
        stage("08_final", cleanup);
    }
}  // namespace Lab
