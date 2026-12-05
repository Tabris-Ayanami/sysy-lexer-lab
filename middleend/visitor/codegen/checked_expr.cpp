#include "checked_codegen.h"
namespace Lab
{
    // a[i][j] 的线性下标 = i * 第二维长度 + j；部分下标返回子数组首址。
    Value CheckedCodeGen::address(A::LeftValExpr* n)
    {
        auto&  v    = lookup(n->entry, n);
        Type   t    = v.type;
        size_t used = n->indices ? n->indices->size() : 0;
        if (used > t.shape.size()) fail(n, "too many subscripts");
        if (t.tensor && used && used != t.shape.size()) fail(n, "tensor indexing must specify all dimensions");
        Operand* offset = getImmeI32Operand(0);
        if (n->indices)
            for (size_t k = 0; k < used; ++k)
            {
                auto i = expression(n->indices->at(k));
                if (!i.type.scalar() || i.type.base == DataType::F32 || i.type.base == DataType::VOID)
                    fail(n, "array index must be integer");
                i          = cast(i, DataType::I32, n);
                int stride = 1;
                for (size_t j = k + 1; j < t.shape.size(); ++j) stride *= t.shape[j];
                auto term = scalarBinary(Op::MUL, i, {{DataType::I32, {}, false}, getImmeI32Operand(stride)}, n);
                offset    = scalarBinary(Op::ADD, {{DataType::I32, {}, false}, offset}, term, n).value;
            }
        auto p = used ? element(v.address, t.base, offset) : v.address;
        t.shape.erase(t.shape.begin(), t.shape.begin() + used);
        if (t.scalar()) t.tensor = false;
        return {t, p, used ? nullptr : v.extent};
    }
    Value CheckedCodeGen::expression(A::ExprNode* n)
    {
        if (dynamic_cast<A::LiteralExpr*>(n)) return *constant(n);
        if (auto x = dynamic_cast<A::LeftValExpr*>(n))
        {
            if (auto c = constant(n)) return *c;
            auto a = address(x);
            return a.type.scalar() ? load(a) : a;
        }
        if (auto x = dynamic_cast<A::CallExpr*>(n)) return call(x);
        if (auto x = dynamic_cast<A::CommaExpr*>(n))
        {
            Value v;
            for (auto e : *x->exprs) v = expression(e);
            return v;
        }
        if (auto x = dynamic_cast<A::UnaryExpr*>(n))
        {
            auto v = expression(x->expr);
            if (x->op == Op::ADD)
            {
                if (v.type.base == DataType::VOID || (!v.type.scalar() && !v.type.tensor))
                    fail(n, "invalid unary operand");
                return v;
            }
            if (x->op == Op::SUB)
            {
                // 浮点负号用 -0.0 减操作数，才能把 +0.0 正确变为 -0.0。
                Value zero{{v.type.base, {}, false},
                    v.type.base == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(-0.0f))
                                                 : getImmeI32Operand(0)};
                return v.type.tensor ? tensorBinary(Op::SUB, zero, v, n) : scalarBinary(Op::SUB, zero, v, n);
            }
            auto b = truth(v, n);
            auto r = reg();
            emit(new IcmpInst(DataType::I1, ICmpOp::EQ, b.value, getImmeI32Operand(0), r));
            return {{DataType::I1, {}, false}, r};
        }
        auto x = dynamic_cast<A::BinaryExpr*>(n);
        if (!x) fail(n, "unsupported expression");
        if (x->op == Op::ASSIGN)
        {
            auto l = dynamic_cast<A::LeftValExpr*>(x->lhs);
            if (!l) fail(n, "assignment requires an lvalue");
            if (lookup(l->entry, n).readonly) fail(n, "cannot assign to const variable");
            auto dst = address(l), src = expression(x->rhs);
            if (dst.type.tensor)
            {
                copyTensor(dst, src, n);
                return dst;
            }
            if (!dst.type.scalar()) fail(n, "cannot assign a whole ordinary array");
            src = cast(src, dst.type.base, n);
            emit(new StoreInst(dst.type.base, src.value, dst.value));
            return src;
        }
        if (x->op == Op::AND || x->op == Op::OR)
        {
            auto yes = function->createBlock(), no = function->createBlock(), end = function->createBlock();
            condition(n, yes, no);
            block = yes;
            jump(end);
            block = no;
            jump(end);
            block    = end;
            auto r   = reg();
            auto phi = new PhiInst(DataType::I1, r);
            phi->addIncoming(getImmeI32Operand(1), getLabelOperand(yes->blockId));
            phi->addIncoming(getImmeI32Operand(0), getLabelOperand(no->blockId));
            emit(phi);
            return {{DataType::I1, {}, false}, r};
        }
        auto a = expression(x->lhs), b = expression(x->rhs);
        // 对整数 a/(5-4-1) 给出诊断；浮点除零按 IEEE 浮点语义保留。
        if (x->op == Op::DIV || x->op == Op::MOD)
        {
            auto c = constant(x->rhs);
            if (a.type.base != DataType::F32 && b.type.base != DataType::F32 && c && c->type.base == DataType::I32 &&
                static_cast<ImmeI32Operand*>(c->value)->value == 0)
                fail(n, "integer division by constant zero");
        }
        if (a.type.tensor || b.type.tensor) return tensorBinary(x->op, a, b, n);
        return scalarBinary(x->op, a, b, n);
    }
    Value CheckedCodeGen::call(A::CallExpr* n)
    {
        std::string name   = n->func->getName();
        bool        timing = name == "starttime" || name == "stoptime";
        if (timing) name = "_sysy_" + name;
        // 局部同名变量会遮蔽函数名，也必须拒绝调用。
        for (auto it = scopes.rbegin(); it != scopes.rend(); ++it)
            if (it->count(name)) fail(n, "called object is a variable");
        if (!signatures.count(name)) fail(n, "undefined function " + name);
        auto&  sig  = signatures.at(name);
        size_t argc = n->args ? n->args->size() : 0;
        if (argc != (timing ? 0 : sig.params.size())) fail(n, "argument count mismatch for " + name);
        CallInst::argList args;
        Value             result{sig.result, nullptr};
        if (sig.result.tensor)
        {
            result.value = allocate(sig.result);
            args.emplace_back(DataType::PTR, result.value);
        }
        if (timing)
            args.emplace_back(DataType::I32, getImmeI32Operand(n->line_num));
        else
            for (size_t k = 0; k < argc; ++k)
            {
                auto a        = expression(n->args->at(k));
                auto expected = sig.params[k];
                if (expected.scalar())
                {
                    a = cast(a, expected.base, n);
                    args.emplace_back(expected.base, a.value);
                }
                else
                {
                    // SysY 运行库数组接口接收连续元素首址，可传入多维数组；用户函数仍严格检查秩。
                    if (a.type.scalar() || a.type.base != expected.base ||
                        (sig.ast && a.type.shape.size() != expected.shape.size()))
                        fail(n, "array/tensor parameter type mismatch");
                    if (expected.tensor != a.type.tensor && sig.ast)
                        fail(n, "tensor and ordinary array parameter mismatch");
                    for (size_t j = 1; j < expected.shape.size(); ++j)
                        if (a.type.shape[j] != expected.shape[j]) fail(n, "array/tensor parameter shape mismatch");
                    args.emplace_back(DataType::PTR, a.value);
                    if (expected.tensor)
                        args.emplace_back(
                            DataType::I32, a.type.shape[0] < 0 ? a.extent : getImmeI32Operand(a.type.shape[0]));
                }
            }
        if (!sig.result.tensor && sig.result.base != DataType::VOID) result.value = reg();
        emit(new CallInst(sig.result.tensor ? DataType::VOID : sig.result.base,
            name,
            args,
            sig.result.tensor ? nullptr : result.value));
        return result;
    }
}  // namespace Lab
