#include "checked_codegen.h"
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
namespace Lab
{
    // 诊断直接指出源码行号，避免让 LLVM 替我们发现类型错误。
    void CheckedCodeGen::fail(A::Node* n, const std::string& message)
    {
        throw std::runtime_error("line " + std::to_string(n ? n->line_num : 0) + ": " + message);
    }
    Type CheckedCodeGen::typeOf(A::Type* t)
    {
        Type out;
        out.base   = t->getBaseType() == A::Type_t::FLOAT  ? DataType::F32
                     : t->getBaseType() == A::Type_t::VOID ? DataType::VOID
                                                           : DataType::I32;
        out.tensor = dynamic_cast<TensorType*>(t) != nullptr;
        return out;
    }
    // 从内向外查找实现遮蔽；重复定义只检查当前层。
    Variable& CheckedCodeGen::lookup(A::Entry* e, A::Node* n)
    {
        for (auto it = scopes.rbegin(); it != scopes.rend(); ++it)
            if (it->count(e->getName())) return it->at(e->getName());
        fail(n, "undefined variable " + e->getName());
    }
    void CheckedCodeGen::declare(const std::string& name, const Variable& v, A::Node* n)
    {
        if (scopes.back().count(name)) fail(n, "duplicate variable " + name);
        if (scopes.size() == 1 && signatures.count(name)) fail(n, "variable conflicts with function " + name);
        scopes.back()[name] = v;
    }
    Operand* CheckedCodeGen::reg() { return getRegOperand(function->getNewRegId()); }
    bool     CheckedCodeGen::terminated() const { return !block->insts.empty() && block->insts.back()->isTerminator(); }
    void     CheckedCodeGen::emit(Instruction* i)
    {
        // return 后仍检查后续源码，但把它放进不可达块，保证每块只有一个终结指令。
        if (terminated()) block = function->createBlock();
        block->insert(i);
    }
    void CheckedCodeGen::jump(Block* target)
    {
        if (!terminated()) emit(new BrUncondInst(getLabelOperand(target->blockId)));
    }
    Operand* CheckedCodeGen::allocate(const Type& t)
    {
        auto r = reg();
        // 局部存储统一放在入口，mem2reg 可以用支配树安全地提升标量。
        function->blocks.begin()->second->insts.push_front(new AllocaInst(t.base, r, t.shape));
        return r;
    }
    Operand* CheckedCodeGen::element(Operand* p, DataType t, Operand* offset)
    {
        auto r = reg();
        emit(new GEPInst(t, DataType::I32, p, r, {}, {offset}));
        return r;
    }
    Value CheckedCodeGen::load(Value a)
    {
        auto r = reg();
        emit(new LoadInst(a.type.base, a.value, r));
        return {a.type, r};
    }
    // 常量直接转换；非常量用 LLVM 的显式转换指令。
    Value CheckedCodeGen::cast(Value v, DataType t, A::Node* n)
    {
        if (!v.type.scalar() || v.type.base == DataType::VOID || t == DataType::VOID)
            fail(n, "expected a numeric scalar");
        if (v.type.base == t) return v;
        if (t == DataType::I1) return truth(v, n);
        if (auto i = dynamic_cast<ImmeI32Operand*>(v.value))
        {
            v.value = t == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(float(i->value)))
                                         : getImmeI32Operand(i->value);
        }
        else if (auto f = dynamic_cast<ImmeF32Operand*>(v.value))
        {
            if (!std::isfinite(f->value) || double(f->value) < -2147483648.0 || double(f->value) >= 2147483648.0)
                fail(n, "float-to-int constant is out of range");
            v.value = getImmeI32Operand(int(f->value));
        }
        else
        {
            if (v.type.base == DataType::I1)
            {
                auto r = reg();
                emit(new ZextInst(DataType::I1, DataType::I32, v.value, r));
                v.value     = r;
                v.type.base = DataType::I32;
                if (t == DataType::I32) return v;
            }
            auto r = reg();
            if (t == DataType::F32)
                emit(new SI2FPInst(v.value, r));
            else
                emit(new FP2SIInst(v.value, r));
            v.value = r;
        }
        v.type.base = t;
        return v;
    }
    Value CheckedCodeGen::truth(Value v, A::Node* n)
    {
        if (!v.type.scalar() || v.type.base == DataType::VOID) fail(n, "condition must be scalar");
        if (v.type.base == DataType::I1) return v;
        auto r = reg();
        if (v.type.base == DataType::F32)
            emit(new FcmpInst(DataType::F32, FCmpOp::UNE, v.value, getImmeF32Operand(0), r));
        else
            emit(new IcmpInst(DataType::I32, ICmpOp::NE, v.value, getImmeI32Operand(0), r));
        return {{DataType::I1, {}, false}, r};
    }
    Value CheckedCodeGen::scalarBinary(Op op, Value a, Value b, A::Node* n)
    {
        if (!a.type.scalar() || !b.type.scalar()) fail(n, "ordinary arrays cannot participate in arithmetic");
        DataType t = a.type.base == DataType::F32 || b.type.base == DataType::F32 ? DataType::F32 : DataType::I32;
        if (op == Op::MOD && t == DataType::F32) fail(n, "remainder requires integer operands");
        a = cast(a, t, n);
        b = cast(b, t, n);
        if ((op == Op::DIV || op == Op::MOD) && t == DataType::I32)
        {
            if (auto c = dynamic_cast<ImmeI32Operand*>(b.value); c && c->value == 0)
                fail(n, "integer division by zero");
        }
        auto                              r  = reg();
        static const std::map<Op, ICmpOp> ic = {{Op::EQ, ICmpOp::EQ},
            {Op::NEQ, ICmpOp::NE},
            {Op::LT, ICmpOp::SLT},
            {Op::LE, ICmpOp::SLE},
            {Op::GT, ICmpOp::SGT},
            {Op::GE, ICmpOp::SGE}};
        static const std::map<Op, FCmpOp> fc = {{Op::EQ, FCmpOp::OEQ},
            {Op::NEQ, FCmpOp::UNE},
            {Op::LT, FCmpOp::OLT},
            {Op::LE, FCmpOp::OLE},
            {Op::GT, FCmpOp::OGT},
            {Op::GE, FCmpOp::OGE}};
        if (ic.count(op))
        {
            if (t == DataType::F32)
                emit(new FcmpInst(t, fc.at(op), a.value, b.value, r));
            else
                emit(new IcmpInst(t, ic.at(op), a.value, b.value, r));
            return {{DataType::I1, {}, false}, r};
        }
        static const std::map<Op, ME::Operator> ints   = {{Op::ADD, ME::Operator::ADD},
              {Op::SUB, ME::Operator::SUB},
              {Op::MUL, ME::Operator::MUL},
              {Op::DIV, ME::Operator::DIV},
              {Op::MOD, ME::Operator::MOD}};
        static const std::map<Op, ME::Operator> floats = {{Op::ADD, ME::Operator::FADD},
            {Op::SUB, ME::Operator::FSUB},
            {Op::MUL, ME::Operator::FMUL},
            {Op::DIV, ME::Operator::FDIV}};
        if (!ints.count(op)) fail(n, "unsupported scalar operator");
        emit(new ArithmeticInst(t == DataType::F32 ? floats.at(op) : ints.at(op), t, a.value, b.value, r));
        return {{t, {}, false}, r};
    }

    // 专用于维度、const、全局初值；不执行调用，不把普通变量误当常量。
    std::optional<Value> CheckedCodeGen::constant(A::ExprNode* n)
    {
        if (auto x = dynamic_cast<A::LiteralExpr*>(n))
        {
            if (x->literal.type == A::floatType)
                return Value{{DataType::F32, {}, false}, getImmeF32Operand(x->literal.getFloat())};
            return Value{{DataType::I32, {}, false}, getImmeI32Operand(int(uint32_t(x->literal.getLL())))};
        }
        if (auto x = dynamic_cast<A::LeftValExpr*>(n))
        {
            auto& v = lookup(x->entry, n);
            if (!v.readonly || v.constants.empty()) return {};
            size_t offset = 0, k = 0;
            if (x->indices)
                for (auto i : *x->indices)
                {
                    auto c = constant(i);
                    if (!c || c->type.base != DataType::I32 || k >= v.type.shape.size()) return {};
                    int index = static_cast<ImmeI32Operand*>(c->value)->value;
                    if (index < 0 || index >= v.type.shape[k]) fail(n, "constant array subscript out of bounds");
                    offset = offset * v.type.shape[k++] + index;
                }
            if (k != v.type.shape.size()) return {};
            return Value{{v.type.base, {}, false}, v.constants.at(offset)};
        }
        if (auto x = dynamic_cast<A::UnaryExpr*>(n))
        {
            auto c = constant(x->expr);
            if (!c) return {};
            // 三目表达式两支先转 double，避免 int 先被提升成 float 而丢失低位。
            double v = c->type.base == DataType::F32 ? double(static_cast<ImmeF32Operand*>(c->value)->value)
                                                     : double(static_cast<ImmeI32Operand*>(c->value)->value);
            if (x->op == Op::NOT) return Value{{DataType::I32, {}, false}, getImmeI32Operand(v == 0)};
            if (x->op == Op::SUB)
            {
                c->value = c->type.base == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(float(-v)))
                                                         : getImmeI32Operand(int(uint32_t(0) - uint32_t(int64_t(v))));
            }
            return c;
        }
        auto x = dynamic_cast<A::BinaryExpr*>(n);
        if (!x || x->op == Op::ASSIGN) return {};
        auto a = constant(x->lhs), b = constant(x->rhs);
        if (!a || !b) return {};
        bool   fp = a->type.base == DataType::F32 || b->type.base == DataType::F32;
        double av = a->type.base == DataType::F32 ? double(static_cast<ImmeF32Operand*>(a->value)->value)
                                                  : double(static_cast<ImmeI32Operand*>(a->value)->value);
        double bv = b->type.base == DataType::F32 ? double(static_cast<ImmeF32Operand*>(b->value)->value)
                                                  : double(static_cast<ImmeI32Operand*>(b->value)->value);
        // 大整数乘积不能经 double 中转；直接保留低 32 位，与 IR 的 i32 运算一致。
        if (!fp && (x->op == Op::ADD || x->op == Op::SUB || x->op == Op::MUL))
        {
            uint32_t u = uint32_t(int64_t(av)), v = uint32_t(int64_t(bv));
            uint32_t r = x->op == Op::ADD ? u + v : x->op == Op::SUB ? u - v : u * v;
            return Value{{DataType::I32, {}, false}, getImmeI32Operand(int(r))};
        }
        double result  = 0;
        bool   logical = false;
        if ((x->op == Op::DIV || x->op == Op::MOD) && !fp && bv == 0) fail(n, "constant division by zero");
        switch (x->op)
        {
            case Op::ADD: result = av + bv; break;
            case Op::SUB: result = av - bv; break;
            case Op::MUL: result = av * bv; break;
            case Op::DIV: result = fp ? av / bv : double(int64_t(av) / int64_t(bv)); break;
            case Op::MOD:
                if (fp) fail(n, "float remainder");
                result = int64_t(av) % int64_t(bv);
                break;
            case Op::EQ:
                result  = av == bv;
                logical = true;
                break;
            case Op::NEQ:
                result  = av != bv;
                logical = true;
                break;
            case Op::LT:
                result  = av < bv;
                logical = true;
                break;
            case Op::LE:
                result  = av <= bv;
                logical = true;
                break;
            case Op::GT:
                result  = av > bv;
                logical = true;
                break;
            case Op::GE:
                result  = av >= bv;
                logical = true;
                break;
            case Op::AND:
                result  = av != 0 && bv != 0;
                logical = true;
                break;
            case Op::OR:
                result  = av != 0 || bv != 0;
                logical = true;
                break;
            default: return {};
        }
        if (fp && !logical) return Value{{DataType::F32, {}, false}, getImmeF32Operand(float(result))};
        // 通过无符号模运算实现 i32 截断，避免 C++ 有符号溢出。
        return Value{{DataType::I32, {}, false}, getImmeI32Operand(int(uint32_t(int64_t(result))))};
    }
    std::vector<int> CheckedCodeGen::dimensions(std::vector<A::ExprNode*>* ds, bool param, A::Node* n)
    {
        std::vector<int> out;
        if (!ds) return out;
        int64_t total = 1;
        for (auto d : *ds)
        {
            auto c = constant(d);
            if (!c || c->type.base != DataType::I32) fail(n, "dimension must be a constant integer");
            int v = static_cast<ImmeI32Operand*>(c->value)->value;
            if (!(param && out.empty() && v == -1) && v <= 0) fail(n, "dimension must be positive");
            if (v > 0) total *= v;
            if (total > std::numeric_limits<int>::max() / 4) fail(n, "array size exceeds supported address range");
            out.push_back(v);
        }
        return out;
    }
    // 花括号对应当前能对齐的子数组；省略的尾部保留 nullptr，随后补零。
    std::vector<A::ExprNode*> CheckedCodeGen::flatten(A::InitDecl* init, const std::vector<int>& dims)
    {
        std::vector<size_t> sizes(dims.size() + 1, 1);
        for (size_t i = dims.size(); i > 0; --i) sizes[i - 1] = sizes[i] * dims[i - 1];
        std::vector<A::ExprNode*>                         out(sizes[0], nullptr);
        std::function<void(A::InitDecl*, size_t, size_t)> fill = [&](A::InitDecl* p, size_t start, size_t depth) {
            if (auto e = dynamic_cast<A::Initializer*>(p))
            {
                out.at(start) = e->init_val;
                return;
            }
            auto   list = dynamic_cast<A::InitializerList*>(p);
            size_t pos = start, end = start + sizes[depth];
            for (auto item : *list->init_list)
            {
                if (pos >= end) fail(p, "too many initializer elements");
                if (dynamic_cast<A::Initializer*>(item))
                {
                    fill(item, pos, dims.size());
                    ++pos;
                }
                else
                {
                    size_t sub = std::min(depth + 1, dims.size());
                    while (sub < dims.size() && (pos - start) % sizes[sub] != 0) ++sub;
                    fill(item, pos, sub);
                    pos += sizes[sub];
                }
            }
        };
        if (init) fill(init, 0, 0);
        return out;
    }
}  // namespace Lab
