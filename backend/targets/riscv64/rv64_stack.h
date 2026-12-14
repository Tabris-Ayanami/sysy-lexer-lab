#pragma once
#include <middleend/module/ir_module.h>
#include <cstdint>
#include <map>
#include <ostream>
#include <string>
#include <vector>

// 实验五采用指导书中的全栈分配法。每条 IR 只临时借用少量物理寄存器，
// 结果立即写回自己的栈槽，因此跨基本块和跨函数调用都能找到原来的值。
namespace Lab::RV64
{
    using namespace ME;

    // 李易洲2414107
    // 发射整个模块，输出可由 RISC-V 汇编器直接处理的文本。
    void generate(Module& module, std::ostream& output);

    class StackEmitter
    {
        Function& function;
        std::ostream& out;
        // s0 固定在调用前的 sp。低地址方向依次放 ra、旧 s0、寄存器值和数组。
        int64_t used = 16;
        std::map<Operand*, int64_t> slots;       // IR 寄存器 -> 相对 s0 的负偏移
        std::map<Operand*, int64_t> objects;     // 静态 alloca -> 实际存储区
        std::vector<int64_t> phiTemps;           // 同一条边上的 phi 需要同时赋值

        int64_t reserve(int64_t bytes);
        void planFrame();
        void address(std::string dest, std::string base, int64_t offset);
        void memory(std::string op, std::string reg, std::string base, int64_t offset);
        void read(Operand* value, std::string reg);
        void save(Operand* value, std::string reg);
        void readFloat(Operand* value, std::string reg);
        void saveFloat(Operand* value, std::string reg);

        void arguments(const CallInst::argList& args, bool incoming);
        void call(CallInst& inst);
        void finish(RetInst& inst);
        void allocate(AllocaInst& inst);
        void element(GEPInst& inst);
        void arithmetic(ArithmeticInst& inst);
        void compare(IcmpInst& inst);
        void compareFloat(FcmpInst& inst);
        std::string label(size_t id) const;
        void jump(size_t from, Operand* target);
        void select(size_t block, Instruction* inst);

      public:
        // 王璞2414006
        // 每个函数独立规划栈帧，递归调用时也不会共用局部变量。
        StackEmitter(Function& f, std::ostream& stream) : function(f), out(stream) {}
        void run();
    };
}  // namespace Lab::RV64
