#include "lab_optimizer.h"
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
namespace Lab
{

    // 浮点结果为无穷或 NaN 时保留原指令，避免生成不受支持的字面量。
    static Operand* foldFloat(ArithmeticInst* x, ImmeF32Operand* a, ImmeF32Operand* b)
    {
        if (!a || !b) return nullptr;
        float out;
        switch (x->opcode)
        {
            case ME::Operator::FADD: out = a->value + b->value; break;
            case ME::Operator::FSUB: out = a->value - b->value; break;
            case ME::Operator::FMUL: out = a->value * b->value; break;
            case ME::Operator::FDIV: out = a->value / b->value; break;
            default: return nullptr;
        }
        return std::isfinite(out) ? getImmeF32Operand(out) : nullptr;
    }

    // 用无符号数模拟 i32 加减乘的回绕。除法、取余仍按有符号数计算。
    static Operand* foldInteger(ArithmeticInst* x, ImmeI32Operand* a, ImmeI32Operand* b)
    {
        if (!a || !b) return nullptr;
        int      av = a->value, bv = b->value;
        uint32_t u = uint32_t(av), v = uint32_t(bv), out;
        switch (x->opcode)
        {
            case ME::Operator::ADD: out = u + v; break;
            case ME::Operator::SUB: out = u - v; break;
            case ME::Operator::MUL: out = u * v; break;
            case ME::Operator::DIV:
            case ME::Operator::MOD:
                // 除数为零或商无法用 i32 表示时，不能在编译器内直接求值。
                if (bv == 0 || (av == std::numeric_limits<int>::min() && bv == -1)) return nullptr;
                out = x->opcode == ME::Operator::DIV ? uint32_t(av / bv) : uint32_t(av % bv);
                break;
            case ME::Operator::BITAND: out = u & v; break;
            case ME::Operator::BITXOR: out = u ^ v; break;
            default: return nullptr;
        }
        return getImmeI32Operand(int(out));
    }

    // 比较结果是 0 或 1。区分有符号比较和无符号比较。
    static Operand* compareInts(IcmpInst* x, ImmeI32Operand* a, ImmeI32Operand* b)
    {
        if (!a || !b) return nullptr;
        bool out = false;
        switch (x->cond)
        {
            case ICmpOp::EQ: out = a->value == b->value; break;
            case ICmpOp::NE: out = a->value != b->value; break;
            case ICmpOp::SGT: out = a->value > b->value; break;
            case ICmpOp::SGE: out = a->value >= b->value; break;
            case ICmpOp::SLT: out = a->value < b->value; break;
            case ICmpOp::SLE: out = a->value <= b->value; break;
            case ICmpOp::UGT: out = uint32_t(a->value) > uint32_t(b->value); break;
            case ICmpOp::UGE: out = uint32_t(a->value) >= uint32_t(b->value); break;
            case ICmpOp::ULT: out = uint32_t(a->value) < uint32_t(b->value); break;
            case ICmpOp::ULE: out = uint32_t(a->value) <= uint32_t(b->value); break;
        }
        return getImmeI32Operand(out);
    }

    // 有序不等要求两个操作数都不是 NaN，无序不等允许 NaN。
    static Operand* compareFloats(FcmpInst* x, ImmeF32Operand* a, ImmeF32Operand* b)
    {
        if (!a || !b) return nullptr;
        bool out = false;
        switch (x->cond)
        {
            case FCmpOp::OEQ: out = a->value == b->value; break;
            case FCmpOp::ONE: out = !std::isunordered(a->value, b->value) && a->value != b->value; break;
            case FCmpOp::UNE: out = a->value != b->value; break;
            case FCmpOp::OGT: out = a->value > b->value; break;
            case FCmpOp::OGE: out = a->value >= b->value; break;
            case FCmpOp::OLT: out = a->value < b->value; break;
            case FCmpOp::OLE: out = a->value <= b->value; break;
            default: return nullptr;
        }
        return getImmeI32Operand(out);
    }

    // value 查询操作数对应的常量。返回 nullptr 表示本次不能安全折叠。
    Operand* fold(Instruction* i, const std::function<Operand*(Operand*)>& value)
    {
        auto intValue   = [&](Operand* p) -> ImmeI32Operand* { return dynamic_cast<ImmeI32Operand*>(value(p)); };
        auto floatValue = [&](Operand* p) -> ImmeF32Operand* { return dynamic_cast<ImmeF32Operand*>(value(p)); };
        if (auto x = dynamic_cast<ArithmeticInst*>(i))
        {
            if (x->dt == DataType::F32)
                return foldFloat(x, floatValue(x->lhs), floatValue(x->rhs));
            return foldInteger(x, intValue(x->lhs), intValue(x->rhs));
        }
        if (auto x = dynamic_cast<IcmpInst*>(i))
            return compareInts(x, intValue(x->lhs), intValue(x->rhs));
        if (auto x = dynamic_cast<FcmpInst*>(i))
            return compareFloats(x, floatValue(x->lhs), floatValue(x->rhs));

        // 布尔值扩展、整数转浮点、浮点转整数。最后一种必须先检查范围。
        if (auto x = dynamic_cast<ZextInst*>(i))
        {
            auto a = intValue(x->src);
            return a ? getImmeI32Operand(a->value) : nullptr;
        }
        if (auto x = dynamic_cast<SI2FPInst*>(i))
        {
            auto a = intValue(x->src);
            return a ? getImmeF32Operand(float(a->value)) : nullptr;
        }
        if (auto x = dynamic_cast<FP2SIInst*>(i))
        {
            auto a = floatValue(x->src);
            if (a && std::isfinite(a->value) && double(a->value) >= -2147483648.0 && double(a->value) < 2147483648.0)
                return getImmeI32Operand(int(a->value));
        }
        return nullptr;
    }

    // UNKNOWN 表示证据还不够。NOT_CONSTANT 表示不能用一个常量代替。
    // 例如循环计数器最初为 0，看到回边传入 1 后，必须放弃常量假设。
    enum class State { UNKNOWN, CONSTANT, NOT_CONSTANT };

    struct Lattice
    {
        State state = State::UNKNOWN;
        Operand* constant = nullptr;  // 仅在 CONSTANT 时有值
    };
    static const Lattice varying{State::NOT_CONSTANT, nullptr};

    // 合并两条路径的信息。未知值暂不参与判断，两个相同常量仍是常量。
    static Lattice meet(Lattice left, Lattice right)
    {
        if (left.state == State::UNKNOWN) return right;
        if (right.state == State::UNKNOWN) return left;
        if (left.state != State::CONSTANT || right.state != State::CONSTANT) return varying;
        if (left.constant->getType() != right.constant->getType()) return varying;
        if (left.constant->toString() != right.constant->toString()) return varying;
        return left;
    }

    // 每个函数建立一张使用关系表。某个值变化时，只通知依赖它的指令。
    class Propagation
    {
        Function& function;
        std::map<Operand*, Lattice> values;
        std::map<Operand*, std::vector<Instruction*>> users;
        std::map<Instruction*, Id> owner;        // 指令所在的基本块
        std::set<Id> reachable;
        std::set<std::pair<Id, Id>> edges;       // 已经确认可能执行的控制流边
        std::deque<Instruction*> work;
        std::set<Instruction*> pending;         // 防止同一条指令重复排队

        // 直接读取立即数。寄存器的状态由它的定义决定，地址等其他值保守处理。
        Lattice lookup(Operand* value)
        {
            if (dynamic_cast<ImmeI32Operand*>(value) || dynamic_cast<ImmeF32Operand*>(value))
                return {State::CONSTANT, value};
            if (value->getType() == OperandType::REG) return values[value];
            return varying;
        }

        // 只把尚未排队的指令加入工作表。
        void schedule(Instruction* inst)
        {
            if (pending.insert(inst).second) work.push_back(inst);
        }

        // 状态只会从未知走向常量或非常量，已经确定为非常量就不会再倒退。
        void update(Operand* result, Lattice observed)
        {
            Lattice previous = values[result];
            Lattice current = meet(previous, observed);
            if (previous.state == current.state) return;
            values[result] = current;
            for (Instruction* user : users[result])
            {
                if (reachable.count(owner.at(user))) schedule(user);
            }
        }

        // 第一次进入某块时分析整块。后来增加一条入边时，只有 phi 直接受影响。
        void visitEdge(Id from, Operand* label)
        {
            Id to = static_cast<LabelOperand*>(label)->lnum;
            if (!edges.insert({from, to}).second) return;
            bool firstVisit = reachable.insert(to).second;
            for (Instruction* inst : function.blocks.at(to)->insts)
            {
                if (firstVisit || dynamic_cast<PhiInst*>(inst)) schedule(inst);
            }
        }

        // 条件未知时等待定义更新。条件已知就走一边，运行时才能决定则两边都走。
        void visitBranch(Id from, BrCondInst* branch)
        {
            Lattice condition = lookup(branch->cond);
            if (condition.state == State::UNKNOWN) return;
            if (condition.state == State::CONSTANT)
            {
                int value = static_cast<ImmeI32Operand*>(condition.constant)->value;
                visitEdge(from, value ? branch->trueTar : branch->falseTar);
                return;
            }
            visitEdge(from, branch->trueTar);
            visitEdge(from, branch->falseTar);
        }

        // phi [7,左], [9,右] 在只有左边可达时是 7，左右都可达时就不再是常量。
        Lattice evaluatePhi(Id block, PhiInst* phi)
        {
            Lattice result;
            for (auto [label, input] : phi->incomingVals)
            {
                Id from = static_cast<LabelOperand*>(label)->lnum;
                if (edges.count({from, block})) result = meet(result, lookup(input));
            }
            return result;
        }

        // 普通运算要等所有输入都是常量才能折叠。这里不推测内存和函数调用的结果。
        Lattice evaluate(Instruction* inst)
        {
            if (dynamic_cast<LoadInst*>(inst) || dynamic_cast<CallInst*>(inst) ||
                dynamic_cast<GEPInst*>(inst) || dynamic_cast<AllocaInst*>(inst))
                return varying;

            bool unknown = false;
            bool nonConstant = false;
            uses(inst, [&](Operand*& input) {
                State state = lookup(input).state;
                if (state == State::UNKNOWN) unknown = true;
                if (state == State::NOT_CONSTANT) nonConstant = true;
            });
            if (nonConstant) return varying;
            if (unknown) return {};
            Operand* result = fold(inst, [&](Operand* input) { return lookup(input).constant; });
            if (!result) return varying;
            return {State::CONSTANT, result};
        }

        // 跳转决定哪些边可达，产生结果的指令决定寄存器的状态。
        void visit(Instruction* inst)
        {
            Id block = owner.at(inst);
            if (auto jump = dynamic_cast<BrUncondInst*>(inst))
                visitEdge(block, jump->target);
            else if (auto branch = dynamic_cast<BrCondInst*>(inst))
                visitBranch(block, branch);
            else if (auto phi = dynamic_cast<PhiInst*>(inst))
                update(phi->res, evaluatePhi(block, phi));
            else if (Operand* result = resultOf(inst))
                update(result, evaluate(inst));
        }

        // 建立反向索引。函数形参在运行时传入，入口块一定可达。
        void initialize()
        {
            for (auto& [id, block] : function.blocks)
            {
                for (Instruction* inst : block->insts)
                {
                    owner[inst] = id;
                    uses(inst, [&](Operand*& input) { users[input].push_back(inst); });
                }
            }
            for (auto argument : function.funcDef->argRegs) values[argument.second] = varying;
            Id entry = function.blocks.begin()->first;
            reachable.insert(entry);
            for (Instruction* inst : function.blocks.at(entry)->insts) schedule(inst);
        }

        // 等工作表清空后再改写 IR，否则后发现的回边可能推翻早先的常量判断。
        void rewrite()
        {
            Replacements constants;
            for (auto [reg, value] : values)
            {
                if (value.state == State::CONSTANT) constants[reg] = value.constant;
            }
            replaceUses(function, constants);
            for (auto& [id, block] : function.blocks)
            {
                if (block->insts.empty()) continue;
                auto branch = dynamic_cast<BrCondInst*>(block->insts.back());
                if (!branch) continue;
                auto condition = dynamic_cast<ImmeI32Operand*>(branch->cond);
                if (!condition) continue;
                Operand* target = condition->value ? branch->trueTar : branch->falseTar;
                block->insts.back() = new BrUncondInst(target);
                delete branch;
            }
            // 分支改变后删除不可达块，并修正 phi 的前驱列表。
            cleanup(function);
        }

      public:
        // 分析数据仅属于当前函数，处理下一个函数时重新建立。
        explicit Propagation(Function& f) : function(f) {}

        // 每次出队先取消排队标记，循环回边才可以让同一条指令再次参与分析。
        void run()
        {
            initialize();
            while (!work.empty())
            {
                Instruction* inst = work.front();
                work.pop_front();
                pending.erase(inst);
                visit(inst);
            }
            rewrite();
        }
    };

    // 稀疏条件常量传播入口。空函数没有可分析的入口块。
    void sccp(Function& function)
    {
        if (!function.blocks.empty()) Propagation(function).run();
    }
}  // namespace Lab
