#include "rv64_stack.h"
#include <middleend/pass/lab_optimizer.h>
#include <cstring>
#include <stdexcept>

namespace Lab::RV64
{
    using std::string;
    using std::to_string;

    // 王璞2414006
    // 向上取整。例如 17 字节按 16 字节对齐后需要 32 字节。
    static int64_t alignUp(int64_t bytes, int64_t alignment)
    {
        return (bytes + alignment - 1) / alignment * alignment;
    }

    // 王璞2414006
    // 保留单精度浮点数的原始位。比如 1.0f 的位模式是 0x3f800000，不能直接转成整数 1。
    static int32_t floatBits(float value)
    {
        int32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        return bits;
    }

    // 王璞2414006
    // 全局数组按行依次存放，每个 int 或 float 占四字节。全零全局变量放入 .bss，
    // 避免大数组在目标文件中展开成数百 MB 零字节；非零数组中的连续零合并为 .zero。
    static void emitGlobal(GlbVarDeclInst& global, std::ostream& out)
    {
        if (auto integer = dynamic_cast<ImmeI32Operand*>(global.init))
        {
            if (integer->value == 0)
            {
                out << "\n.bss\n.balign 4\n.globl " << global.name << "\n" << global.name << ":\n    .zero 4\n";
                return;
            }
            out << "\n.data\n.balign 4\n.globl " << global.name << "\n" << global.name << ":\n    .word "
                << integer->value << '\n';
            return;
        }
        if (auto number = dynamic_cast<ImmeF32Operand*>(global.init))
        {
            int32_t bits = floatBits(number->value);
            if (bits == 0)
            {
                out << "\n.bss\n.balign 4\n.globl " << global.name << "\n" << global.name << ":\n    .zero 4\n";
                return;
            }
            out << "\n.data\n.balign 4\n.globl " << global.name << "\n" << global.name << ":\n    .word " << bits
                << '\n';
            return;
        }

        int64_t total = 1;
        for (int dim : global.initList.arrayDims) total *= dim;
        bool allZero = true;
        for (auto& element : global.initList.initList)
        {
            int32_t bits = global.dt == DataType::F32 ? floatBits(element.getFloat()) : element.getInt();
            if (bits != 0)
            {
                allZero = false;
                break;
            }
        }
        if (allZero)
        {
            out << "\n.bss\n.balign 4\n.globl " << global.name << "\n" << global.name << ":\n    .zero " << total * 4
                << '\n';
            return;
        }

        out << "\n.data\n.balign 4\n.globl " << global.name << "\n" << global.name << ":\n";
        int64_t zeros   = total - global.initList.initList.size();
        int64_t pending = 0;
        for (auto& element : global.initList.initList)
        {
            int32_t bits = global.dt == DataType::F32 ? floatBits(element.getFloat()) : element.getInt();
            if (bits == 0)
            {
                ++pending;
                continue;
            }
            if (pending) out << "    .zero " << pending * 4 << '\n';
            pending = 0;
            out << "    .word " << bits << '\n';
        }
        if (pending + zeros > 0) out << "    .zero " << (pending + zeros) * 4 << '\n';
    }

    // 李易洲2414107
    // 全局数据只生成一次。每个函数使用独立的栈槽表和基本块标签。
    void generate(Module& module, std::ostream& output)
    {
        for (auto global : module.globalVars) emitGlobal(*global, output);
        output << "\n.text\n";
        for (Function* function : module.functions) StackEmitter(*function, output).run();
        output << "\n.section .note.GNU-stack,\"\",@progbits\n";
    }

    // 王璞2414006
    // 栈向低地址增长。返回这块空间相对于 s0 的起始偏移。
    int64_t StackEmitter::reserve(int64_t bytes)
    {
        used += alignUp(bytes, 8);
        return -used;
    }

    // 王璞2414006
    // 第一遍只分配位置。寄存器槽统一用 8 字节，既能存整数也能存完整的 64 位指针。
    // alloca 的结果是地址，地址所指的对象还需要另分空间。
    void StackEmitter::planFrame()
    {
        for (auto& arg : function.funcDef->argRegs) slots[arg.second] = reserve(8);
        for (auto& [id, block] : function.blocks)
        {
            size_t phiCount = 0;
            for (Instruction* inst : block->insts)
            {
                if (Operand* result = Lab::resultOf(inst)) slots[result] = reserve(8);
                if (dynamic_cast<PhiInst*>(inst)) ++phiCount;
                auto allocation = dynamic_cast<AllocaInst*>(inst);
                if (!allocation || allocation->count) continue;

                int64_t bytes = allocation->dt == DataType::PTR ? 8 : 4;
                for (int dim : allocation->dims) bytes *= dim;
                objects[allocation->res] = reserve(bytes);
            }
            // 不同跳转不会同时执行，因此所有边可以共用一套暂存槽。
            while (phiTemps.size() < phiCount) phiTemps.push_back(reserve(8));
        }
    }

    // 王璞2414006
    // addi 的立即数只有 12 位。大数组或大栈帧的偏移先装到专用临时寄存器 t6。
    void StackEmitter::address(string dest, string base, int64_t offset)
    {
        if (offset >= -2048 && offset <= 2047)
            out << "    addi " << dest << ", " << base << ", " << offset << '\n';
        else
            out << "    li t6, " << offset << "\n    add " << dest << ", " << base << ", t6\n";
    }

    // 王璞2414006
    // 生成一次访存。偏移超出指令范围时先算完整地址，再从 0(t6) 读写。
    void StackEmitter::memory(string op, string reg, string base, int64_t offset)
    {
        if (offset < -2048 || offset > 2047)
        {
            address("t6", base, offset);
            base = "t6";
            offset = 0;
        }
        out << "    " << op << " " << reg << ", " << offset << "(" << base << ")\n";
    }

    // 王璞2414006
    // 把 IR 值取到整数寄存器。全局符号代表地址，真正的读取由 load 指令完成。
    void StackEmitter::read(Operand* value, string reg)
    {
        if (auto integer = dynamic_cast<ImmeI32Operand*>(value))
            out << "    li " << reg << ", " << integer->value << '\n';
        else if (auto number = dynamic_cast<ImmeF32Operand*>(value))
            out << "    li " << reg << ", " << floatBits(number->value) << '\n';
        else if (auto global = dynamic_cast<GlobalOperand*>(value))
            out << "    la " << reg << ", " << global->name << '\n';
        else if (value->getType() == OperandType::REG)
            memory("ld", reg, "s0", slots.at(value));
        else if (value->getType() == OperandType::UNKNOWN && value->toString() == "undef")
            out << "    li " << reg << ", 0\n";  // 未定义值允许任选一个具体值。
        else
            throw std::runtime_error("Unsupported RV64 operand: " + value->toString());
    }

    // 王璞2414006
    // 将物理寄存器写回栈槽。下一条指令可以马上复用这个物理寄存器。
    void StackEmitter::save(Operand* value, string reg)
    {
        memory("sd", reg, "s0", slots.at(value));
    }

    // 王璞2414006
    // 浮点槽同样保留原始位。fmv 只搬运位，不改变数值。
    void StackEmitter::readFloat(Operand* value, string reg)
    {
        read(value, "t5");
        out << "    fmv.w.x " << reg << ", t5\n";
    }

    // 王璞2414006
    // 与 readFloat 相反，取出浮点寄存器的低 32 位并存回统一的栈槽。
    void StackEmitter::saveFloat(Operand* value, string reg)
    {
        out << "    fmv.x.w t5, " << reg << '\n';
        save(value, "t5");
    }

    // 王璞2414006
    // 调用者和被调用者按相同顺序安排参数。浮点先用 fa0~fa7，用尽后按整数规则传递。
    // 整数和指针先用 a0~a7，其余参数依次放在调用时 sp、sp+8、sp+16 等位置。
    void StackEmitter::arguments(const CallInst::argList& args, bool incoming)
    {
        int intCount = 0;
        int floatCount = 0;
        int64_t stackOffset = 0;
        for (auto [type, value] : args)
        {
            if (type == DataType::F32 && floatCount < 8)
            {
                string reg = "fa" + to_string(floatCount++);
                if (incoming) saveFloat(value, reg);
                else readFloat(value, reg);
            }
            else if (intCount < 8)
            {
                string reg = "a" + to_string(intCount++);
                if (incoming) save(value, reg);
                else read(value, reg);
            }
            else
            {
                if (incoming)
                {
                    memory("ld", "t0", "s0", stackOffset);
                    save(value, "t0");
                }
                else
                {
                    read(value, "t0");
                    memory("sd", "t0", "sp", stackOffset);
                }
                stackOffset += 8;
            }
        }
    }

    // 王璞2414006
    // 所有跨调用的值都已写回栈中。调用前留出足够的额外参数空间并保持 16 字节对齐。
    void StackEmitter::call(CallInst& inst)
    {
        if (inst.funcName == "llvm.trap")
        {
            out << "    ebreak\n";  // 例如动态张量形状不匹配，立即终止执行。
            return;
        }
        // 至少前八个参数能进寄存器。混合传参时可能多留几个空槽，不影响偏移。
        int64_t extra = inst.args.size() > 8 ? alignUp((inst.args.size() - 8) * 8, 16) : 0;
        if (extra) address("sp", "sp", -extra);
        arguments(inst.args, false);
        out << "    call " << inst.funcName << '\n';
        if (extra) address("sp", "sp", extra);

        if (!inst.res) return;
        if (inst.retType == DataType::F32) saveFloat(inst.res, "fa0");
        else save(inst.res, "a0");
    }

    // 王璞2414006
    // 返回时以 s0 找回调用前的栈顶，一次释放固定空间和运行时分配的张量。
    void StackEmitter::finish(RetInst& inst)
    {
        if (inst.rt == DataType::F32) readFloat(inst.res, "fa0");
        else if (inst.res) read(inst.res, "a0");
        out << "    mv sp, s0\n    ld ra, -8(sp)\n    ld s0, -16(sp)\n    ret\n";
    }

    // 王璞2414006
    // 保存返回地址和原来的帧指针，然后按基本块顺序翻译。块间控制流由显式跳转决定。
    void StackEmitter::run()
    {
        planFrame();
        string name = function.funcDef->funcName;
        out << "\n.balign 4\n.globl " << name << "\n.type " << name << ", @function\n" << name << ":\n";
        out << "    addi sp, sp, -16\n    sd ra, 8(sp)\n    sd s0, 0(sp)\n    addi s0, sp, 16\n";
        address("sp", "s0", -alignUp(used, 16));
        arguments(function.funcDef->argRegs, true);
        for (auto& [id, block] : function.blocks)
        {
            out << label(id) << ":\n";
            for (Instruction* inst : block->insts) select(id, inst);
        }
        out << ".size " << name << ", .-" << name << '\n';
    }
}  // namespace Lab::RV64
