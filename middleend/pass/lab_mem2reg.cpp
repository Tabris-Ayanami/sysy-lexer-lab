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

    // 所有变量共用一个 undef 标记，真正的类型由使用它的指令给出。
    static Operand* undefinedValue()
    {
        static Undefined value;
        return &value;
    }

    // 一个栈槽对应源码中的一个局部变量，地址就是 alloca 的结果。
    struct Slot
    {
        AllocaInst* allocation = nullptr;
        std::set<Id> accesses;     // 读过或写过这个变量的基本块
        std::set<Id> definitions;  // 含有 store 的基本块
        bool escaped = false;      // 地址被传给其他指令，无法跟踪全部读写
        bool hasLoad = false;
        bool readBeforeWrite = false;
    };
    using Slots = std::map<Operand*, Slot>;

    // 按指令顺序记录一次地址使用。只有直接读写的标量才能去掉内存。
    static void recordAccess(Slot& slot, Operand* address, Instruction* inst, Id block)
    {
        slot.accesses.insert(block);
        auto load = dynamic_cast<LoadInst*>(inst);
        auto store = dynamic_cast<StoreInst*>(inst);
        if (load && load->ptr == address)
        {
            slot.hasLoad = true;
            // 扫描到这里还没遇到本块的 store，这次读取可能依赖上一轮循环。
            if (!slot.definitions.count(block)) slot.readBeforeWrite = true;
        }
        else if (store && store->ptr == address && store->val != address)
        {
            slot.definitions.insert(block);
        }
        else
        {
            // 例如把地址传给函数，函数内部也可能修改它。
            slot.escaped = true;
        }
    }

    // 入口块只执行一次。收集其中的标量 alloca，再排除地址逃逸的变量。
    static Slots collectSlots(Function& function)
    {
        Slots slots;
        for (Instruction* inst : function.blocks.begin()->second->insts)
        {
            auto allocation = dynamic_cast<AllocaInst*>(inst);
            if (allocation && allocation->dims.empty() && !allocation->count)
                slots[allocation->res].allocation = allocation;
        }
        for (auto& [id, block] : function.blocks)
        {
            for (Instruction* inst : block->insts)
            {
                uses(inst, [&, id = id](Operand*& address) {
                    if (slots.count(address)) recordAccess(slots.at(address), address, inst, id);
                });
            }
        }
        for (auto it = slots.begin(); it != slots.end();)
        {
            if (it->second.escaped) it = slots.erase(it);
            else ++it;
        }
        return slots;
    }

    // 简单提升。store 7, x 后的 load x 可以直接换成 7。
    // 没有任何读取的变量只需删除写入。其余变量留给完整提升。
    static void promoteLocal(Function& function, Slots& slots)
    {
        std::set<Operand*> local;
        std::set<Instruction*> removed;
        for (auto& [address, slot] : slots)
        {
            bool sameBlock = slot.accesses.size() == 1 && !slot.readBeforeWrite;
            if (!slot.hasLoad || sameBlock)
            {
                local.insert(address);
                removed.insert(slot.allocation);
            }
        }
        if (local.empty()) return;
        for (Operand* address : local) slots.erase(address);

        Replacements replacements;
        for (auto& [id, block] : function.blocks)
        {
            std::map<Operand*, Operand*> latest;
            for (Instruction* inst : block->insts)
            {
                auto store = dynamic_cast<StoreInst*>(inst);
                auto load = dynamic_cast<LoadInst*>(inst);
                if (store && local.count(store->ptr))
                {
                    latest[store->ptr] = store->val;
                    removed.insert(inst);
                }
                else if (load && local.count(load->ptr))
                {
                    // 筛选时已保证本块中有更早的写入。
                    replacements[load->res] = latest.at(load->ptr);
                    removed.insert(inst);
                }
            }
        }
        // 先统一追踪替换链，再删除旧指令，避免留下已删除寄存器的引用。
        replaceUses(function, replacements);
        eraseInstructions(function, removed);
    }

    // 完整提升。每次只处理一个函数，以下数据在各步骤之间共享。
    class Promotion
    {
        Function& function;
        Graph graph;
        const Slots& slots;
        std::map<PhiInst*, Operand*> phiOwner;  // 只处理本轮新建的 phi
        std::map<Operand*, std::vector<Operand*>> versions;
        Replacements replacements;
        std::set<Instruction*> removed;

        // 若左右分支分别写 x=1 和 x=2，汇合处需要 x3=phi [1,左], [2,右]。
        // 新 phi 也定义了 x，因此它的支配边界可能仍需要 phi。
        void insertPhis(Operand* address, const Slot& slot)
        {
            std::deque<Id> work(slot.definitions.begin(), slot.definitions.end());
            std::set<Id> queued = slot.definitions;
            std::set<Id> placed;
            while (!work.empty())
            {
                Id definition = work.front();
                work.pop_front();
                for (Id join : graph.frontier[definition])
                {
                    if (!placed.insert(join).second) continue;
                    Operand* result = getRegOperand(function.getNewRegId());
                    auto phi = new PhiInst(slot.allocation->dt, result);
                    function.blocks.at(join)->insts.push_front(phi);
                    phiOwner[phi] = address;
                    if (queued.insert(join).second) work.push_back(join);
                }
            }
        }

        // 从当前块走向后继时，把当前版本填入后继 phi 对应的那条边。
        // 循环回边也在这里填值，所以不用递归进入已经访问过的循环头。
        void fillSuccessors(Id id)
        {
            for (Id next : graph.next[id])
            {
                for (Instruction* inst : function.blocks.at(next)->insts)
                {
                    auto phi = dynamic_cast<PhiInst*>(inst);
                    if (!phi || !phiOwner.count(phi)) continue;
                    Operand* address = phiOwner.at(phi);
                    phi->addIncoming(versions.at(address).back(), getLabelOperand(id));
                }
            }
        }

        // 栈顶是当前路径上最近的定义。每次压栈都记下地址，退出时逐一撤销。
        void renameBlock(Id id)
        {
            std::vector<Operand*> pushed;
            for (Instruction* inst : function.blocks.at(id)->insts)
            {
                auto phi = dynamic_cast<PhiInst*>(inst);
                auto store = dynamic_cast<StoreInst*>(inst);
                auto load = dynamic_cast<LoadInst*>(inst);
                if (phi && phiOwner.count(phi))
                {
                    Operand* address = phiOwner.at(phi);
                    versions[address].push_back(phi->res);
                    pushed.push_back(address);
                }
                else if (store && slots.count(store->ptr))
                {
                    versions[store->ptr].push_back(store->val);
                    pushed.push_back(store->ptr);
                    removed.insert(inst);
                }
                else if (load && slots.count(load->ptr))
                {
                    replacements[load->res] = versions.at(load->ptr).back();
                    removed.insert(inst);
                }
            }
            fillSuccessors(id);
            // 沿支配树递归，子块继承本块的版本，兄弟分支互不影响。
            for (Id child : graph.children[id]) renameBlock(child);
            for (Operand* address : pushed) versions[address].pop_back();
        }

      public:
        // 构建当前函数的控制流图，候选变量由调用者持有。
        Promotion(Function& f, const Slots& candidates) : function(f), graph(f), slots(candidates) {}

        // 先放置所有 phi，再统一重命名，这样前驱访问时后继的 phi 已存在。
        void run()
        {
            graph.dominators();
            for (auto& [address, slot] : slots)
            {
                insertPhis(address, slot);
                versions[address].push_back(undefinedValue());
                removed.insert(slot.allocation);
            }
            renameBlock(graph.rpo.front());
            replaceUses(function, replacements);
            eraseInstructions(function, removed);
        }
    };

    // 入口：先解决无需分析控制流的变量，再处理跨块或依赖回边的变量。
    void mem2reg(Function& function)
    {
        if (function.blocks.empty()) return;
        Slots slots = collectSlots(function);
        promoteLocal(function, slots);
        if (!slots.empty()) Promotion(function, slots).run();
    }
}  // namespace Lab
