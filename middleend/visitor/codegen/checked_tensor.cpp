#include "checked_codegen.h"
#include <algorithm>
namespace Lab
{
    // 静态不等立即报错；动态首维不等则进入 trap 块，正常路径继续。
    void CheckedCodeGen::equalExtent(Operand* a, Operand* b, A::Node* n)
    {
        if (a == b) return;
        auto ac = dynamic_cast<ImmeI32Operand*>(a), bc = dynamic_cast<ImmeI32Operand*>(b);
        if (ac && bc)
        {
            if (ac->value != bc->value) fail(n, "tensor dimension mismatch");
            return;
        }
        auto ok = function->createBlock(), bad = function->createBlock();
        auto same = scalarBinary(Op::EQ, {{DataType::I32, {}, false}, a}, {{DataType::I32, {}, false}, b}, n);
        emit(new BrCondInst(same.value, getLabelOperand(ok->blockId), getLabelOperand(bad->blockId)));
        block = bad;
        emit(new CallInst(DataType::VOID, "llvm.trap"));
        // trap 实际不会返回；自环为该基本块提供合法终结指令。
        emit(new BrUncondInst(getLabelOperand(bad->blockId)));
        block = ok;
    }
    void CheckedCodeGen::sameShape(Value a, Value b, A::Node* n)
    {
        if (!a.type.tensor || !b.type.tensor || a.type.base != b.type.base ||
            a.type.shape.size() != b.type.shape.size())
            fail(n, "tensor element type/rank mismatch");
        for (size_t k = 0; k < a.type.shape.size(); ++k)
        {
            auto av = a.type.shape[k] < 0 ? a.extent : getImmeI32Operand(a.type.shape[k]);
            auto bv = b.type.shape[k] < 0 ? b.extent : getImmeI32Operand(b.type.shape[k]);
            equalExtent(av, bv, n);
        }
    }
    // 普通数组与张量共享连续内存；张量的高级运算降为标量循环。
    Operand* CheckedCodeGen::count(const Value& v)
    {
        int tail = 1;
        for (size_t k = 1; k < v.type.shape.size(); ++k) tail *= v.type.shape[k];
        if (v.type.shape[0] > 0) return getImmeI32Operand(v.type.shape[0] * tail);
        return scalarBinary(Op::MUL,
            {{DataType::I32, {}, false}, v.extent},
            {{DataType::I32, {}, false}, getImmeI32Operand(tail)},
            nullptr)
            .value;
    }
    // 生成一个 i=0; i<end; ++i 的循环；计数器稍后由 mem2reg 提升为 phi。
    void CheckedCodeGen::countedLoop(Operand* end, const std::function<void(Operand*)>& body)
    {
        Type it{DataType::I32, {}, false};
        auto slot = allocate(it);
        emit(new StoreInst(DataType::I32, getImmeI32Operand(0), slot));
        auto test = function->createBlock(), work = function->createBlock(), done = function->createBlock();
        jump(test);
        block      = test;
        auto index = load({it, slot});
        auto cond  = scalarBinary(Op::LT, index, {it, end}, nullptr);
        emit(new BrCondInst(cond.value, getLabelOperand(work->blockId), getLabelOperand(done->blockId)));
        block = work;
        body(index.value);
        auto next = scalarBinary(Op::ADD, index, {it, getImmeI32Operand(1)}, nullptr);
        emit(new StoreInst(DataType::I32, next.value, slot));
        jump(test);
        block = done;
    }
    void CheckedCodeGen::copyTensor(Value dst, Value src, A::Node* n)
    {
        sameShape(dst, src, n);
        countedLoop(count(dst), [&](Operand* i) {
            auto p     = element(src.value, src.type.base, i);
            auto value = load({{src.type.base, {}, false}, p});
            emit(new StoreInst(dst.type.base, value.value, element(dst.value, dst.type.base, i)));
        });
    }
    Value CheckedCodeGen::tensorBinary(Op op, Value a, Value b, A::Node* n)
    {
        if (op != Op::ADD && op != Op::SUB && op != Op::MUL && op != Op::DIV && op != Op::MOD && op != Op::MATMUL)
            fail(n, "comparison/logical operators do not accept tensors");
        if (a.type.base != b.type.base) fail(n, "tensor operands must have the same element type");
        if (op == Op::MOD && a.type.base != DataType::I32) fail(n, "tensor remainder requires int");
        if ((!a.type.scalar() && !a.type.tensor) || (!b.type.scalar() && !b.type.tensor))
            fail(n, "ordinary array is not a tensor");
        Value out = a.type.tensor ? a : b;
        if (op == Op::MATMUL)
        {
            if (!a.type.tensor || !b.type.tensor || a.type.shape.size() != 2 || b.type.shape.size() != 2)
                fail(n, "matrix multiplication requires MxN and NxP");
            equalExtent(getImmeI32Operand(a.type.shape[1]),
                b.type.shape[0] < 0 ? b.extent : getImmeI32Operand(b.type.shape[0]),
                n);
            out.type.shape = {a.type.shape[0], b.type.shape[1]};
        }
        else if (a.type.tensor && b.type.tensor)
            sameShape(a, b, n);
        if (out.type.shape[0] < 0)
        {
            // 首维来自函数参数，在入口只分配一次，避免外层循环反复增长栈空间。
            int tail = 1;
            for (size_t k = 1; k < out.type.shape.size(); ++k) tail *= out.type.shape[k];
            auto number = reg();
            out.value   = reg();
            auto multiply =
                new ArithmeticInst(ME::Operator::MUL, DataType::I32, out.extent, getImmeI32Operand(tail), number);
            auto inst   = new AllocaInst(out.type.base, out.value);
            inst->count = number;
            auto& entry = function->blocks.begin()->second->insts;
            auto  at    = entry.end();
            if (!entry.empty() && entry.back()->isTerminator()) --at;
            auto inserted = entry.insert(at, multiply);
            entry.insert(inserted + 1, inst);
        }
        else
            out.value = allocate(out.type);
        Type scalar{out.type.base, {}, false}, it{DataType::I32, {}, false};
        if (op == Op::MATMUL)
        {
            int inner = a.type.shape[1], cols = b.type.shape[1];
            countedLoop(count(out), [&](Operand* index) {
                auto row = scalarBinary(Op::DIV, {it, index}, {it, getImmeI32Operand(cols)}, n);
                auto col = scalarBinary(Op::MOD, {it, index}, {it, getImmeI32Operand(cols)}, n);
                auto sum = allocate(scalar);
                auto zero =
                    out.type.base == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(0)) : getImmeI32Operand(0);
                emit(new StoreInst(out.type.base, zero, sum));
                countedLoop(getImmeI32Operand(inner), [&](Operand* k) {
                    auto ai = scalarBinary(
                        Op::ADD, scalarBinary(Op::MUL, row, {it, getImmeI32Operand(inner)}, n), {it, k}, n);
                    auto bi =
                        scalarBinary(Op::ADD, scalarBinary(Op::MUL, {it, k}, {it, getImmeI32Operand(cols)}, n), col, n);
                    auto av      = load({scalar, element(a.value, a.type.base, ai.value)});
                    auto bv      = load({scalar, element(b.value, b.type.base, bi.value)});
                    auto product = scalarBinary(Op::MUL, av, bv, n);
                    auto total   = scalarBinary(Op::ADD, load({scalar, sum}), product, n);
                    emit(new StoreInst(out.type.base, total.value, sum));
                });
                auto total = load({scalar, sum});
                emit(new StoreInst(out.type.base, total.value, element(out.value, out.type.base, index)));
            });
        }
        else
            countedLoop(count(out), [&](Operand* i) {
                auto av    = a.type.tensor ? load({scalar, element(a.value, a.type.base, i)}) : a;
                auto bv    = b.type.tensor ? load({scalar, element(b.value, b.type.base, i)}) : b;
                auto value = scalarBinary(op, av, bv, n);
                emit(new StoreInst(out.type.base, value.value, element(out.value, out.type.base, i)));
            });
        return out;
    }

    // tensor 返回值没有在语法中写维度，先从 return 表达式推导固定形状。
    // 该遍历只保存类型/常量，不分配 IR 寄存器，也不执行函数。
    void CheckedCodeGen::inferTensorReturn(Signature& sig)
    {
        if (!sig.result.shape.empty()) return;
        if (sig.building) fail(sig.ast, "recursive tensor return requires a statically known result shape");
        sig.building = true;
        scopes.emplace_back();
        if (sig.ast->params)
            for (size_t k = 0; k < sig.params.size(); ++k)
            {
                Variable v;
                v.type = sig.params[k];
                declare(sig.ast->params->at(k)->entry->getName(), v, sig.ast);
            }
        std::function<Type(A::ExprNode*)> infer = [&](A::ExprNode* e) -> Type {
            if (auto l = dynamic_cast<A::LeftValExpr*>(e))
            {
                Type   t = lookup(l->entry, e).type;
                size_t k = l->indices ? l->indices->size() : 0;
                if (k > t.shape.size()) fail(e, "too many subscripts");
                t.shape.erase(t.shape.begin(), t.shape.begin() + k);
                if (t.scalar()) t.tensor = false;
                return t;
            }
            if (auto l = dynamic_cast<A::LiteralExpr*>(e)) return typeOf(l->literal.type);
            if (auto u = dynamic_cast<A::UnaryExpr*>(e)) return infer(u->expr);
            if (auto b = dynamic_cast<A::BinaryExpr*>(e))
            {
                auto a = infer(b->lhs), c = infer(b->rhs);
                Type t = a.tensor ? a : c;
                if (b->op == Op::MATMUL && a.shape.size() == 2 && c.shape.size() == 2)
                    t.shape = {a.shape[0], c.shape[1]};
                return t;
            }
            if (auto c = dynamic_cast<A::CallExpr*>(e))
            {
                if (!signatures.count(c->func->getName())) fail(e, "undefined tensor function");
                auto& other = signatures.at(c->func->getName());
                if (other.result.tensor) inferTensorReturn(other);
                return other.result;
            }
            fail(e, "cannot infer tensor return shape");
        };
        std::function<void(A::StmtNode*)> walk = [&](A::StmtNode* s) {
            if (!s) return;
            if (auto b = dynamic_cast<A::BlockStmt*>(s))
            {
                scopes.emplace_back();
                if (b->stmts)
                    for (auto x : *b->stmts) walk(x);
                scopes.pop_back();
            }
            else if (auto d = dynamic_cast<A::VarDeclStmt*>(s))
            {
                for (auto item : *d->decl->decls)
                {
                    auto     l = static_cast<A::LeftValExpr*>(item->lval);
                    Variable v;
                    v.type       = typeOf(d->decl->type);
                    v.type.shape = dimensions(l->indices, false, l);
                    v.readonly   = d->decl->isConstDecl;
                    if (v.readonly)
                        for (auto e : flatten(item->init, v.type.shape))
                        {
                            auto c = e ? constant(e)
                                       : std::optional<Value>(Value{{v.type.base, {}, false},
                                             v.type.base == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(0))
                                                                          : getImmeI32Operand(0)});
                            if (!c) fail(item, "nonconstant initializer");
                            v.constants.push_back(c->value);
                        }
                    declare(l->entry->getName(), v, l);
                }
            }
            else if (auto r = dynamic_cast<A::ReturnStmt*>(s))
            {
                auto t = infer(r->retExpr);
                if (!t.tensor || t.base != sig.result.base ||
                    std::any_of(t.shape.begin(), t.shape.end(), [](int d) { return d <= 0; }))
                    fail(s, "tensor return must have a fixed compile-time shape");
                if (!sig.result.shape.empty() && sig.result.shape != t.shape)
                    fail(s, "inconsistent tensor return shapes");
                sig.result = t;
            }
            else if (auto c = dynamic_cast<A::IfStmt*>(s))
            {
                walk(c->thenStmt);
                walk(c->elseStmt);
            }
            else if (auto w = dynamic_cast<A::WhileStmt*>(s))
                walk(w->body);
            else if (auto f = dynamic_cast<A::ForStmt*>(s))
            {
                scopes.emplace_back();
                walk(f->init);
                walk(f->body);
                scopes.pop_back();
            }
        };
        walk(sig.ast->body);
        scopes.pop_back();
        sig.building = false;
        if (sig.result.shape.empty()) fail(sig.ast, "tensor return shape not found");
    }
}  // namespace Lab
