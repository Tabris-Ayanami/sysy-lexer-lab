#pragma once
#include <middleend/module/ir_module.h>
#include <middleend/pass.h>
#include <functional>
#include <set>
#include <unordered_map>
namespace Lab
{
    using namespace ME;
    using Id = size_t;
    // 所有 pass 共用“定义/使用”接口，避免某个 pass 漏改 phi 或 call 的操作数。
    Operand* resultOf(Instruction* i);
    void     uses(Instruction* i, const std::function<void(Operand*&)>& action);
    using Replacements = std::map<Operand*, Operand*>;
    Operand* resolve(Operand* value, Replacements& replacements);
    void     replaceUses(Function& f, Replacements& replacements);
    bool     removable(Instruction* i);
    struct Graph
    {
        std::map<Id, std::set<Id>> next, prev, children, frontier;
        std::map<Id, Id>           idom;
        std::vector<Id>            rpo;
        explicit Graph(Function& f);
        void dominators();
        bool dominates(Id a, Id b) const;
    };
    void cleanup(Function& f);
    void mem2reg(Function& f);
    void deadCode(Function& f);
    void sccp(Function& f);
    void commonExpressions(Function& f);
    void loopInvariants(Function& f);
    void localMemory(Function& f);
    void optimize(Module& m);
    // 适配教师 FunctionPass 接口；算法仍保留为短函数，便于逐个阅读和单独运行。
    class LabFunctionPass final : public ME::FunctionPass
    {
        void (*action)(Function&);

      public:
        explicit LabFunctionPass(void (*fn)(Function&)) : action(fn) {}
        void runOnFunction(Function& function) override { action(function); }
    };
    // 常量折叠只接受没有未定义行为的运算，不能把除零等情况算成普通数字。
    Operand* fold(Instruction* i, const std::function<Operand*(Operand*)>& value);
}  // namespace Lab
