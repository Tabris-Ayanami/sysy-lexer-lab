#include "lab_optimizer.h"
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
namespace Lab
{
    // 折叠使用与 LLVM i32 相同的 32 位回绕；有符号除法溢出和除零不折叠。
    Operand* fold(Instruction* i, const std::function<Operand*(Operand*)>& value)
    {
        auto intValue   = [&](Operand* p) -> ImmeI32Operand* { return dynamic_cast<ImmeI32Operand*>(value(p)); };
        auto floatValue = [&](Operand* p) -> ImmeF32Operand* { return dynamic_cast<ImmeF32Operand*>(value(p)); };
        if (auto x = dynamic_cast<ArithmeticInst*>(i))
        {
            if (x->dt == DataType::F32)
            {
                auto a = floatValue(x->lhs), b = floatValue(x->rhs);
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
            auto a = intValue(x->lhs), b = intValue(x->rhs);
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
                    if (bv == 0 || (av == std::numeric_limits<int>::min() && bv == -1)) return nullptr;
                    out = x->opcode == ME::Operator::DIV ? uint32_t(av / bv) : uint32_t(av % bv);
                    break;
                case ME::Operator::BITAND: out = u & v; break;
                case ME::Operator::BITXOR: out = u ^ v; break;
                default: return nullptr;
            }
            return getImmeI32Operand(int(out));
        }
        if (auto x = dynamic_cast<IcmpInst*>(i))
        {
            auto a = intValue(x->lhs), b = intValue(x->rhs);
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
        if (auto x = dynamic_cast<FcmpInst*>(i))
        {
            auto a = floatValue(x->lhs), b = floatValue(x->rhs);
            if (!a || !b) return nullptr;
            bool out = false;
            switch (x->cond)
            {
                case FCmpOp::OEQ: out = a->value == b->value; break;
                case FCmpOp::ONE:
                case FCmpOp::UNE: out = a->value != b->value; break;
                case FCmpOp::OGT: out = a->value > b->value; break;
                case FCmpOp::OGE: out = a->value >= b->value; break;
                case FCmpOp::OLT: out = a->value < b->value; break;
                case FCmpOp::OLE: out = a->value <= b->value; break;
                default: return nullptr;
            }
            return getImmeI32Operand(out);
        }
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
    // 三层格：未知(0) -> 单一常量(1) -> 非常量(2)。信息只能向下变化，因此必终止。
    struct Lattice
    {
        int      kind = 0;
        Operand* c    = nullptr;
    };
    static Lattice meet(Lattice a, Lattice b)
    {
        if (a.kind == 0) return b;
        if (b.kind == 0) return a;
        if (a.kind == 1 && b.kind == 1 && a.c->toString() == b.c->toString() && a.c->getType() == b.c->getType())
            return a;
        return {2, nullptr};
    }
    void sccp(Function& f)
    {
        std::map<Operand*, Lattice>                   values;
        std::map<Operand*, std::vector<Instruction*>> users;
        std::map<Instruction*, Id>                    owner;
        std::set<Id>                                  executable;
        std::set<std::pair<Id, Id>>                   edges;
        std::deque<Instruction*>                      queue;
        std::set<Instruction*>                        pending;
        auto                                          schedule = [&](Instruction* i) {
            if (pending.insert(i).second) queue.push_back(i);
        };
        for (auto& [id, b] : f.blocks)
            for (auto i : b->insts)
            {
                owner[i] = id;
                uses(i, [&](Operand*& p) { users[p].push_back(i); });
            }
        for (auto a : f.funcDef->argRegs) values[a.second] = {2, nullptr};
        auto get = [&](Operand* p) -> Lattice {
            if (dynamic_cast<ImmeI32Operand*>(p) || dynamic_cast<ImmeF32Operand*>(p)) return {1, p};
            if (p->getType() != OperandType::REG) return {2, nullptr};
            return values[p];
        };
        auto update = [&](Operand* r, Lattice v) {
            Lattice before = values[r], after = meet(before, v);
            if (before.kind != after.kind || before.c != after.c)
            {
                values[r] = after;
                for (auto use : users[r])
                    if (executable.count(owner[use])) schedule(use);
            }
        };
        auto edge = [&](Id from, Id to) {
            if (!edges.insert({from, to}).second) return;
            if (executable.insert(to).second)
                for (auto i : f.blocks.at(to)->insts) schedule(i);
            else
                for (auto i : f.blocks.at(to)->insts)
                    if (dynamic_cast<PhiInst*>(i)) schedule(i);
        };
        if (f.blocks.empty()) return;
        Id entry = f.blocks.begin()->first;
        executable.insert(entry);
        for (auto i : f.blocks.at(entry)->insts) schedule(i);
        // 稀疏工作表只重算受影响的使用者；phi 只汇合已确认可执行的边。
        while (!queue.empty())
        {
            auto i = queue.front();
            queue.pop_front();
            pending.erase(i);
            Id id = owner[i];
            if (auto b = dynamic_cast<BrUncondInst*>(i))
            {
                edge(id, static_cast<LabelOperand*>(b->target)->lnum);
                continue;
            }
            if (auto b = dynamic_cast<BrCondInst*>(i))
            {
                auto c = get(b->cond);
                if (c.kind == 1)
                    edge(id,
                        static_cast<LabelOperand*>(static_cast<ImmeI32Operand*>(c.c)->value ? b->trueTar : b->falseTar)
                            ->lnum);
                if (c.kind == 2)
                {
                    edge(id, static_cast<LabelOperand*>(b->trueTar)->lnum);
                    edge(id, static_cast<LabelOperand*>(b->falseTar)->lnum);
                }
                continue;
            }
            auto r = resultOf(i);
            if (!r) continue;
            if (auto p = dynamic_cast<PhiInst*>(i))
            {
                Lattice v;
                for (auto [label, input] : p->incomingVals)
                    if (edges.count({static_cast<LabelOperand*>(label)->lnum, id})) v = meet(v, get(input));
                update(r, v);
                continue;
            }
            bool unknown = false, over = false;
            uses(i, [&](Operand*& p) {
                auto v = get(p);
                unknown |= v.kind == 0;
                over |= v.kind == 2;
            });
            if (dynamic_cast<LoadInst*>(i) || dynamic_cast<CallInst*>(i) || dynamic_cast<GEPInst*>(i) ||
                dynamic_cast<AllocaInst*>(i))
            {
                update(r, {2, nullptr});
                continue;
            }
            if (over)
                update(r, {2, nullptr});
            else if (!unknown)
            {
                auto c = fold(i, [&](Operand* p) { return get(p).c; });
                update(r, c ? Lattice{1, c} : Lattice{2, nullptr});
            }
        }
        Replacements replacements;
        for (auto [p, v] : values)
            if (v.kind == 1) replacements[p] = v.c;
        replaceUses(f, replacements);
        for (auto& [id, b] : f.blocks)
            if (!b->insts.empty())
                if (auto br = dynamic_cast<BrCondInst*>(b->insts.back()))
                {
                    if (auto c = dynamic_cast<ImmeI32Operand*>(br->cond))
                    {
                        b->insts.back() = new BrUncondInst(c->value ? br->trueTar : br->falseTar);
                        delete br;
                    }
                }
        // 改写分支后立即同步前驱与 phi，保证每一个 pass 的输出本身也是合法 IR。
        cleanup(f);
    }
}  // namespace Lab
