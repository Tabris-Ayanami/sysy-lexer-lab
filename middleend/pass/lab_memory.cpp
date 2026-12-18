#include "lab_optimizer.h"

namespace Lab
{
    // 表项 (类型, 地址) -> 当前可以直接使用的 SSA 值。
    // 空表表示尚无证据，绝不能把“没有查到”当成读到了 0。
    using Location = std::pair<DataType, Operand*>;
    using Values = std::map<Location, Operand*>;

    // 写入后所有可能重叠的旧值都失效。刚写入的值可以转发给下一次读。
    static void recordStore(Values& known, StoreInst* store, const Addresses& addresses,
                            const std::set<Operand*>& tracked)
    {
        auto ptr = addresses.key(store->ptr);
        for (auto it = known.begin(); it != known.end();)
        {
            if (addresses.mayAlias(it->first.second, ptr)) it = known.erase(it);
            else ++it;
        }
        // 跳过只写过一次、从未读过的地址，避免大数组初始化时表越来越大。
        if (tracked.count(ptr)) known[{store->dt, ptr}] = store->val;
    }

    // 同一套扫描逻辑用两次。分析时只传递信息，改写时才把冗余指令记入删除集合。
    class MemoryPass
    {
        Function& f;
        const Effects& effects;
        Addresses addresses;
        std::set<Operand*> tracked;
        Replacements replacements;
        std::set<Instruction*> removed;
        std::map<Id, Values> out;  // 从各块离开时，哪些地址的值已知
        std::map<Id, std::map<Location, PhiInst*>> joins;

        // 调用键包含函数名、返回类型和每个实参，去掉等号左边不同的结果寄存器。
        void visitCall(CallInst* call, Values& known, std::map<std::string, Operand*>& calls, bool rewrite)
        {
            if (!effects.pure.count(call->funcName))
            {
                known.clear();  // 未知调用可能通过指针或全局变量修改任意内存。
                return;
            }
            if (!rewrite || !call->res) return;
            std::string text = call->toString();
            std::string key = text.substr(text.find(" = ") + 3);
            if (!calls.count(key)) calls[key] = call->res;
            else
            {
                replacements[call->res] = calls.at(key);
                removed.insert(call);
            }
        }

        // calls 每进一个基本块重新建立，保证被复用的调用就在当前调用之前。
        // 纯函数不读取内存，别处写数组不会改变相同参数的计算结果。
        Values scan(Block& block, Values known, bool rewrite)
        {
            std::map<std::string, Operand*> calls;
            for (Instruction* inst : block.insts)
            {
                if (auto store = dynamic_cast<StoreInst*>(inst))
                {
                    Location loc = {store->dt, addresses.key(store->ptr)};
                    // 同一地址已经保存了完全相同的值，第二次写回不会改变内存。
                    if (rewrite && known.count(loc) && known.at(loc) == store->val)
                        removed.insert(store);
                    recordStore(known, store, addresses, tracked);
                }
                else if (auto call = dynamic_cast<CallInst*>(inst))
                    visitCall(call, known, calls, rewrite);
                else if (auto load = dynamic_cast<LoadInst*>(inst))
                {
                    Location loc = {load->dt, addresses.key(load->ptr)};
                    if (rewrite && known.count(loc) && known.at(loc) != load->res)
                    {
                        replacements[load->res] = known.at(loc);
                        removed.insert(load);
                    }
                    // 分析阶段固定记录最后一次读取的原寄存器。最终统一替换所有引用，
                    // 包括后继块 phi 的输入，因此这里不需要边分析边修改 IR。
                    known[loc] = load->res;
                }
            }
            return known;
        }

        // 汇合点只保留每条入边都提供的地址。一条路径没有值就不能删 load。
        // 若左边写 3、右边写 5，地址相同但值不同，用 phi 根据实际来路选 3 或 5。
        Values merge(Id id, const std::set<Id>& predecessors)
        {
            Values result;
            if (predecessors.empty()) return result;
            for (auto [loc, first] : out[*predecessors.begin()])
            {
                bool available = true;
                bool same = true;
                for (Id pred : predecessors)
                {
                    if (!out[pred].count(loc))
                    {
                        available = false;
                        break;
                    }
                    if (out[pred].at(loc) != first) same = false;
                }
                if (!available) continue;
                if (same) result[loc] = first;
                else
                {
                    // 回边会让同一汇合点被多次访问，同一位置始终使用同一个 phi。
                    auto& phi = joins[id][loc];
                    if (!phi) phi = new PhiInst(loc.first, getRegOperand(f.getNewRegId()));
                    for (Id pred : predecessors)
                        phi->incomingVals[getLabelOperand(pred)] = out[pred].at(loc);
                    result[loc] = phi->res;
                }
            }
            return result;
        }

      public:
        // 只跟踪读过或重复写过的地址。地址信息和替换表的作用域都是单个函数。
        MemoryPass(Function& function, const Effects& info) : f(function), effects(info), addresses(f, info)
        {
            std::set<Operand*> written;
            for (auto& [id, block] : f.blocks)
            {
                for (Instruction* inst : block->insts)
                {
                    if (auto load = dynamic_cast<LoadInst*>(inst)) tracked.insert(addresses.key(load->ptr));
                    if (auto store = dynamic_cast<StoreInst*>(inst))
                    {
                        auto ptr = addresses.key(store->ptr);
                        if (!written.insert(ptr).second) tracked.insert(ptr);
                    }
                }
            }
        }

        // 块内优化：每个块从空表开始，处理重复 load、先写后读和重复纯函数调用。
        void local()
        {
            for (auto& [id, block] : f.blocks) scan(*block, {}, true);
            replaceUses(f, replacements);
            eraseInstructions(f, removed);
        }

        // 跨块优化：从空表出发，按逆后序反复计算出口信息，直到回边也稳定。
        // 分析时不删除任何指令，避免还没看到另一条路径就错误地替换读取。
        void global()
        {
            if (tracked.empty() || f.blocks.size() < 2) return;
            Graph graph(f);
            bool changed = true;
            while (changed)
            {
                changed = false;
                for (Id id : graph.rpo)
                {
                    Values after = scan(*f.blocks.at(id), merge(id, graph.prev[id]), false);
                    if (out[id] == after) continue;
                    out[id] = std::move(after);
                    changed = true;
                }
            }
            for (Id id : graph.rpo)
            {
                scan(*f.blocks.at(id), merge(id, graph.prev[id]), true);
                // 先把新 phi 接入基本块，才能在统一替换时更新它们的输入。
                // 没有被后续读取用到的 phi，交给紧接着的死代码消除清理。
                for (auto [loc, phi] : joins[id]) f.blocks.at(id)->insertFront(phi);
            }
            replaceUses(f, replacements);
            eraseInstructions(f, removed);
        }
    };

    void localMemory(Function& f, const Effects& effects) { MemoryPass(f, effects).local(); }
    void globalMemory(Function& f, const Effects& effects) { MemoryPass(f, effects).global(); }
}  // namespace Lab
