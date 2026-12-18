#pragma once
#include <middleend/module/ir_module.h>
#include <middleend/pass.h>
#include <functional>
#include <set>
#include <map>
#include <vector>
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
    // 删除集合中的指令，调用前先替换掉它们的使用位置。
    void eraseInstructions(Function& function, const std::set<Instruction*>& removed);
    bool     removable(Instruction* i);
    struct Graph
    {
        // CFG 描述程序能往哪里走，支配树描述到达某块前必须经过哪些块。
        std::map<Id, std::set<Id>> next;      // 后继块
        std::map<Id, std::set<Id>> prev;      // 前驱块
        std::map<Id, std::set<Id>> children;  // 支配树中的直接子节点
        std::map<Id, std::set<Id>> frontier;  // 支配边界，用于放置 phi
        // idom[B] 是 B 最近的严格支配者，入口约定指向自己。
        std::map<Id, Id>           idom;
        std::vector<Id>            rpo;  // 从入口深搜得到的逆后序，只包含可达块
        explicit Graph(Function& f);
        void dominators();
        bool dominates(Id a, Id b) const;
    };
    void cleanup(Function& f);
    void mem2reg(Function& f);
    void deadCode(Function& f);
    void sccp(Function& f);
    void commonExpressions(Function& f);
    void tailRecursion(Function& f);
    // 函数名只在本模块内有效。每次编译重新分析，避免不同模块互相影响。
    struct Effects
    {
        std::set<std::string> pure;  // 结果只依赖参数，不读写内存
        std::set<std::string> safe;  // 还保证可以在原本不执行的路径上提前计算
        std::map<Operand*, size_t> globalSizes;  // 全局对象的元素个数
        explicit Effects(Module& module);
    };
    // 读写同一地址、可能互相覆盖、允许提前读取，是三种不同的判断。
    class Addresses
    {
        std::map<Operand*, size_t> sizes;
        std::map<Operand*, Operand*> representative, base;
        std::map<Operand*, int> offsets;

      public:
        Addresses(Function& f, const Effects& effects);
        Operand* key(Operand* p) const;
        bool mayAlias(Operand* a, Operand* b) const;
        bool inBounds(Operand* p) const;
    };
    void loopInvariants(Function& f, const Effects& effects);
    void localMemory(Function& f, const Effects& effects);
    void globalMemory(Function& f, const Effects& effects);
    void optimize(Module& m);
    // 适配教师 FunctionPass 接口；算法仍保留为短函数，便于逐个阅读和单独运行。
    class LabFunctionPass final : public ME::FunctionPass
    {
        std::function<void(Function&)> action;

      public:
        explicit LabFunctionPass(std::function<void(Function&)> fn) : action(fn) {}
        void runOnFunction(Function& function) override { action(function); }
    };
    // 常量折叠只接受没有未定义行为的运算，不能把除零等情况算成普通数字。
    Operand* fold(Instruction* i, const std::function<Operand*(Operand*)>& value);
}  // namespace Lab
