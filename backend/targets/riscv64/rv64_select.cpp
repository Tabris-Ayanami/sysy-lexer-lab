#include "rv64_stack.h"
#include <stdexcept>

namespace Lab::RV64
{
    // 王璞2414006
    // 静态数组在栈帧中已有位置。动态张量要等运行时才知道元素总数。
    void StackEmitter::allocate(AllocaInst& inst)
    {
        if (inst.count)
        {
            read(inst.count, "t0");
            // 一个 int/float 占 4 字节。加 15 后清除低四位，向上对齐到 16 字节。
            out << "    slli t0, t0, 2\n    addi t0, t0, 15\n    andi t0, t0, -16\n";
            out << "    sub sp, sp, t0\n    mv t0, sp\n";
        }
        else
        {
            address("t0", "s0", objects.at(inst.res));
        }
        save(inst.res, "t0");
    }

    // 王璞2414006
    // GEP 只计算地址。例如 a[2][3] 的下标 (0,i,j) 分别乘以 24、12、4 字节。
    // 实验三也会先算好线性下标 i*3+j，这时 dims 为空，只需乘以 4。
    void StackEmitter::element(GEPInst& inst)
    {
        read(inst.basePtr, "t0");
        int64_t stride = 4;
        for (int dim : inst.dims) stride *= dim;
        for (size_t i = 0; i < inst.idxs.size(); ++i)
        {
            read(inst.idxs[i], "t1");
            if (stride == 4) out << "    slli t1, t1, 2\n";
            else out << "    li t2, " << stride << "\n    mul t1, t1, t2\n";
            out << "    add t0, t0, t1\n";
            if (i < inst.dims.size()) stride /= inst.dims[i];
        }
        save(inst.res, "t0");
    }

    // 李易洲2414107
    // SysY int 是 32 位，用带 w 后缀的指令截断并符号扩展。浮点运算使用单精度 .s。
    void StackEmitter::arithmetic(ArithmeticInst& inst)
    {
        static const std::map<Operator, std::string> operations = {
            {Operator::ADD, "addw"}, {Operator::SUB, "subw"}, {Operator::MUL, "mulw"},
            {Operator::DIV, "divw"}, {Operator::MOD, "remw"}, {Operator::BITAND, "and"},
            {Operator::BITXOR, "xor"}, {Operator::SHL, "sllw"}, {Operator::ASHR, "sraw"},
            {Operator::LSHR, "srlw"}, {Operator::FADD, "fadd.s"}, {Operator::FSUB, "fsub.s"},
            {Operator::FMUL, "fmul.s"}, {Operator::FDIV, "fdiv.s"}
        };
        const std::string& op = operations.at(inst.opcode);
        if (inst.dt == DataType::F32)
        {
            readFloat(inst.lhs, "ft0");
            readFloat(inst.rhs, "ft1");
            out << "    " << op << " ft2, ft0, ft1\n";
            saveFloat(inst.res, "ft2");
        }
        else
        {
            read(inst.lhs, "t0");
            read(inst.rhs, "t1");
            out << "    " << op << " t2, t0, t1\n";
            save(inst.res, "t2");
        }
    }

    // 李易洲2414107
    // 相等判断用异或后判零。大于可以交换左右操作数，大于等于可以对小于取反。
    void StackEmitter::compare(IcmpInst& inst)
    {
        read(inst.lhs, "t0");
        read(inst.rhs, "t1");
        switch (inst.cond)
        {
            case ICmpOp::EQ:  out << "    xor t2, t0, t1\n    seqz t2, t2\n"; break;
            case ICmpOp::NE:  out << "    xor t2, t0, t1\n    snez t2, t2\n"; break;
            case ICmpOp::SLT: out << "    slt t2, t0, t1\n"; break;
            case ICmpOp::SGT: out << "    slt t2, t1, t0\n"; break;
            case ICmpOp::SLE: out << "    slt t2, t1, t0\n    xori t2, t2, 1\n"; break;
            case ICmpOp::SGE: out << "    slt t2, t0, t1\n    xori t2, t2, 1\n"; break;
            case ICmpOp::ULT: out << "    sltu t2, t0, t1\n"; break;
            case ICmpOp::UGT: out << "    sltu t2, t1, t0\n"; break;
            case ICmpOp::ULE: out << "    sltu t2, t1, t0\n    xori t2, t2, 1\n"; break;
            case ICmpOp::UGE: out << "    sltu t2, t0, t1\n    xori t2, t2, 1\n"; break;
        }
        save(inst.res, "t2");
    }

    // 李易洲2414107
    // 浮点比较的结果仍是整数 0 或 1。UNE 对相等取反，任意一方是 NaN 时结果也为真。
    void StackEmitter::compareFloat(FcmpInst& inst)
    {
        readFloat(inst.lhs, "ft0");
        readFloat(inst.rhs, "ft1");
        switch (inst.cond)
        {
            case FCmpOp::OEQ: out << "    feq.s t2, ft0, ft1\n"; break;
            case FCmpOp::UNE: out << "    feq.s t2, ft0, ft1\n    xori t2, t2, 1\n"; break;
            case FCmpOp::OLT: out << "    flt.s t2, ft0, ft1\n"; break;
            case FCmpOp::OLE: out << "    fle.s t2, ft0, ft1\n"; break;
            case FCmpOp::OGT: out << "    flt.s t2, ft1, ft0\n"; break;
            case FCmpOp::OGE: out << "    fle.s t2, ft1, ft0\n"; break;
            default: throw std::runtime_error("Unsupported RV64 floating comparison");
        }
        save(inst.res, "t2");
    }

    // 王璞2414006
    // 不同函数的块号会重复，所以局部标签中还要包含函数名。
    std::string StackEmitter::label(size_t id) const
    {
        return ".L" + function.funcDef->funcName + "_" + std::to_string(id);
    }

    // 王璞2414006
    // phi 依据实际经过的前驱边取值。先读完所有旧值，再一起写入新槽。
    // 例如循环中的 x,y 交换，如果直接写 x=y 再写 y=x，就会丢掉原来的 x。
    void StackEmitter::jump(size_t from, Operand* target)
    {
        size_t to = static_cast<LabelOperand*>(target)->lnum;
        std::vector<Operand*> destinations;
        for (Instruction* inst : function.blocks.at(to)->insts)
        {
            auto phi = dynamic_cast<PhiInst*>(inst);
            if (!phi) continue;
            read(phi->incomingVals.at(getLabelOperand(from)), "t0");
            memory("sd", "t0", "s0", phiTemps.at(destinations.size()));
            destinations.push_back(phi->res);
        }
        for (size_t i = 0; i < destinations.size(); ++i)
        {
            memory("ld", "t0", "s0", phiTemps[i]);
            save(destinations[i], "t0");
        }
        // j 的范围只有约 ±1 MiB。tail 用临时寄存器做远跳转，不改写返回地址 ra。
        out << "    tail " << label(to) << '\n';
    }

    // 王璞2414006
    // 第二遍逐条选择指令。t0、t1 放输入，t2 放结果；t5 和 t6 留给浮点搬运和大偏移。
    void StackEmitter::select(size_t block, Instruction* inst)
    {
        if (auto allocation = dynamic_cast<AllocaInst*>(inst)) allocate(*allocation);
        else if (auto gep = dynamic_cast<GEPInst*>(inst)) element(*gep);
        else if (auto load = dynamic_cast<LoadInst*>(inst))
        {
            // 先取出地址，再读该地址中的值。浮点和整数都可以按原始的四字节读写。
            read(load->ptr, "t0");
            memory(load->dt == DataType::PTR ? "ld" : "lw", "t1", "t0", 0);
            save(load->res, "t1");
        }
        else if (auto store = dynamic_cast<StoreInst*>(inst))
        {
            read(store->ptr, "t0");
            read(store->val, "t1");
            memory(store->dt == DataType::PTR ? "sd" : "sw", "t1", "t0", 0);
        }
        else if (auto binary = dynamic_cast<ArithmeticInst*>(inst)) arithmetic(*binary);
        else if (auto integer = dynamic_cast<IcmpInst*>(inst)) compare(*integer);
        else if (auto number = dynamic_cast<FcmpInst*>(inst)) compareFloat(*number);
        else if (auto convert = dynamic_cast<SI2FPInst*>(inst))
        {
            read(convert->src, "t0");
            out << "    fcvt.s.w ft0, t0\n";
            saveFloat(convert->dest, "ft0");
        }
        else if (auto convert = dynamic_cast<FP2SIInst*>(inst))
        {
            readFloat(convert->src, "ft0");
            out << "    fcvt.w.s t0, ft0, rtz\n";  // 向零截断，-2.9 转为 -2。
            save(convert->dest, "t0");
        }
        else if (auto extend = dynamic_cast<ZextInst*>(inst))
        {
            read(extend->src, "t0");
            out << "    andi t0, t0, 1\n";  // i1 扩展到 i32，只保留最低位。
            save(extend->dest, "t0");
        }
        else if (auto branch = dynamic_cast<BrCondInst*>(inst))
        {
            // 短分支只跨过一条远跳转，避免大量 phi 拷贝使分支距离超限。
            // 1f 和 2f 分别指向后面最近的 1: 和 2:，每次只执行一组拷贝。
            read(branch->cond, "t0");
            out << "    bnez t0, 1f\n    tail 2f\n1:\n";
            jump(block, branch->trueTar);
            out << "2:\n";
            jump(block, branch->falseTar);
        }
        else if (auto branch = dynamic_cast<BrUncondInst*>(inst)) jump(block, branch->target);
        else if (auto invoke = dynamic_cast<CallInst*>(inst)) call(*invoke);
        else if (auto result = dynamic_cast<RetInst*>(inst)) finish(*result);
        else if (dynamic_cast<PhiInst*>(inst)) return;  // 已在前驱的 jump 中处理。
        else throw std::runtime_error("Unsupported RV64 instruction: " + inst->toString());
    }
}  // namespace Lab::RV64
