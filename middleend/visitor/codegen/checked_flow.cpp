#include "checked_codegen.h"
#include <middleend/pass/lab_optimizer.h>
#include <algorithm>
namespace Lab
{
    // 先登记函数名字，再处理全局常量，最后计算形参维度和生成函数体。
    void CheckedCodeGen::run(A::Root& root)
    {
        auto builtin = [&](std::string name, DataType ret, std::vector<Type> args) {
            Signature s;
            s.result.base    = ret;
            s.params         = args;
            s.built          = true;
            signatures[name] = s;
            std::vector<DataType> types;
            for (auto& a : args) types.push_back(a.scalar() ? a.base : DataType::PTR);
            module.funcDecls.push_back(new FuncDeclInst(ret, name, types));
        };
        Type i{DataType::I32, {}, false}, f{DataType::F32, {}, false};
        Type ia{DataType::I32, {-1}, false}, fa{DataType::F32, {-1}, false};
        builtin("getint", DataType::I32, {});
        builtin("getch", DataType::I32, {});
        builtin("getfloat", DataType::F32, {});
        builtin("getarray", DataType::I32, {ia});
        builtin("getfarray", DataType::I32, {fa});
        builtin("putint", DataType::VOID, {i});
        builtin("putch", DataType::VOID, {i});
        builtin("putfloat", DataType::VOID, {f});
        builtin("putarray", DataType::VOID, {i, ia});
        builtin("putfarray", DataType::VOID, {i, fa});
        builtin("_sysy_starttime", DataType::VOID, {i});
        builtin("_sysy_stoptime", DataType::VOID, {i});
        // 动态张量形状不匹配时明确终止，避免越界读取。
        builtin("llvm.trap", DataType::VOID, {});
        for (auto s : *root.getStmts())
            if (auto fn = dynamic_cast<A::FuncDeclStmt*>(s))
            {
                auto name = fn->entry->getName();
                if (signatures.count(name)) fail(fn, "duplicate function " + name);
                Signature sig;
                sig.result       = typeOf(fn->retType);
                sig.ast          = fn;
                signatures[name] = sig;
            }
        for (auto s : *root.getStmts())
            if (auto v = dynamic_cast<A::VarDeclStmt*>(s)) variableDeclaration(v->decl, true);
        for (auto& [name, sig] : signatures)
            if (sig.ast && sig.ast->params)
            {
                for (auto p : *sig.ast->params)
                {
                    Type t  = typeOf(p->type);
                    t.shape = dimensions(p->dims, true, p);
                    if (t.base == DataType::VOID || (t.tensor && t.scalar())) fail(p, "invalid parameter type");
                    sig.params.push_back(t);
                }
            }
        if (!signatures.count("main") || !signatures.at("main").ast) fail(&root, "main is missing");
        auto& main = signatures.at("main");
        if (main.result.base != DataType::I32 || main.result.tensor || !main.params.empty())
            fail(main.ast, "main must be int main()");
        for (auto& [name, sig] : signatures)
            if (sig.ast && sig.result.tensor) inferTensorReturn(sig);
        for (auto& [name, sig] : signatures)
            if (sig.ast) functionDefinition(name);
    }

    // 常量与全局初值必须编译期求出；普通局部初值则在声明处执行。
    void CheckedCodeGen::variableDeclaration(A::VarDeclaration* n, bool global)
    {
        for (auto d : *n->decls)
        {
            auto l  = dynamic_cast<A::LeftValExpr*>(d->lval);
            Type t  = typeOf(n->type);
            t.shape = dimensions(l->indices, false, l);
            if (t.base == DataType::VOID || (t.tensor && t.scalar())) fail(d, "invalid variable type");
            if (n->isConstDecl && !d->init) fail(d, "const declaration requires an initializer");
            Variable v;
            v.type     = t;
            v.readonly = n->isConstDecl;
            v.address  = global ? static_cast<Operand*>(getGlobalOperand(l->entry->getName())) : allocate(t);
            // 在初值检查前登记，防止自引用被错误解析成外层同名常量。
            declare(l->entry->getName(), v, d);
            auto& saved = scopes.back().at(l->entry->getName());
            if (t.tensor && dynamic_cast<A::Initializer*>(d->init))
            {
                if (global) fail(d, "global tensor requires a constant initializer list");
                auto rhs = expression(static_cast<A::Initializer*>(d->init)->init_val);
                copyTensor({t, v.address}, rhs, d);
                continue;
            }
            if (!t.scalar() && dynamic_cast<A::Initializer*>(d->init)) fail(d, "array requires braces");
            A::VarAttr attr;
            attr.arrayDims = t.shape;
            // 未写初值的局部数组只分配空间。局部数组写了 {} 则仍须执行下面的补零循环。
            if (!global && !t.scalar() && !d->init) continue;

            // 普通全局数组省略初值或使用 {} 时，只保留维度，交给 .bss 或 zeroinitializer 补零。
            // const 数组仍按原流程记录元素，供后续常量表达式按下标读取。
            auto list = dynamic_cast<A::InitializerList*>(d->init);
            bool emptyList = list && list->init_list->empty();
            if (global && !n->isConstDecl && !t.scalar() && (!d->init || emptyList))
            {
                module.globalVars.push_back(new GlbVarDeclInst(t.base, l->entry->getName(), attr));
                continue;
            }
            auto values = flatten(d->init, t.shape);
            for (size_t k = 0; k < values.size(); ++k)
            {
                Value val{{t.base, {}, false},
                    t.base == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(0)) : getImmeI32Operand(0)};
                // 李易洲2414107
                // 大数组的空缺元素依照语言规则补零。逐个展开会为每个元素产生一条
                // GEP 和一条 store，改用已有的计数循环，避免生成几十万条重复指令。
                // 只合并连续的空缺部分，保证显式初始化表达式仍按源码顺序执行。
                if (!global && d->init && !t.scalar() && !values[k])
                {
                    size_t end = k + 1;
                    while (end < values.size() && !values[end]) ++end;
                    size_t length = end - k;
                    if (length >= 32)
                    {
                        if (n->isConstDecl) saved.constants.insert(saved.constants.end(), length, val.value);
                        Operand* start = element(v.address, t.base, getImmeI32Operand(int(k)));
                        countedLoop(getImmeI32Operand(int(length)), [&](Operand* index) {
                            emit(new StoreInst(t.base, val.value, element(start, t.base, index)));
                        });
                        k = end - 1;
                        continue;
                    }
                }
                if (values[k])
                {
                    if (global || n->isConstDecl)
                    {
                        auto c = constant(values[k]);
                        if (!c) fail(values[k], "initializer is not constant");
                        val = cast(*c, t.base, values[k]);
                    }
                    else
                        val = cast(expression(values[k]), t.base, values[k]);
                }
                if (n->isConstDecl) saved.constants.push_back(val.value);
                if (global)
                {
                    if (t.base == DataType::F32)
                        attr.initList.emplace_back(static_cast<ImmeF32Operand*>(val.value)->value);
                    else
                        attr.initList.emplace_back(static_cast<ImmeI32Operand*>(val.value)->value);
                }
                else if (d->init)
                {
                    auto ptr = t.scalar() ? v.address : element(v.address, t.base, getImmeI32Operand(int(k)));
                    emit(new StoreInst(t.base, val.value, ptr));
                }
            }
            if (global)
            {
                if (t.scalar())
                {
                    auto value = t.base == DataType::F32
                                     ? static_cast<Operand*>(getImmeF32Operand(attr.initList[0].getFloat()))
                                     : getImmeI32Operand(attr.initList[0].getInt());
                    module.globalVars.push_back(new GlbVarDeclInst(t.base, l->entry->getName(), value));
                }
                else
                    module.globalVars.push_back(new GlbVarDeclInst(t.base, l->entry->getName(), attr));
            }
        }
    }
    void CheckedCodeGen::functionDefinition(const std::string& name)
    {
        auto& sig = signatures.at(name);
        if (sig.built) return;
        current      = &sig;
        returnBuffer = nullptr;
        sawReturn    = false;
        function     = new Function(new FuncDefInst(sig.result.tensor ? DataType::VOID : sig.result.base, name));
        module.functions.push_back(function);
        block = function->createBlock();
        scopes.emplace_back();
        // 张量返回采用调用者提供的结果缓冲区，绝不返回局部数组的悬空指针。
        if (sig.result.tensor)
        {
            returnBuffer = reg();
            function->funcDef->argRegs.emplace_back(DataType::PTR, returnBuffer);
        }
        if (sig.ast->params)
            for (size_t k = 0; k < sig.params.size(); ++k)
            {
                auto p   = sig.ast->params->at(k);
                auto t   = sig.params[k];
                auto arg = reg();
                function->funcDef->argRegs.emplace_back(t.scalar() ? t.base : DataType::PTR, arg);
                Variable v;
                v.type = t;
                if (t.scalar())
                {
                    v.address = allocate(t);
                    emit(new StoreInst(t.base, arg, v.address));
                }
                else
                    v.address = arg;
                // tensor a[] 的首维没有静态大小，额外传入 i32 长度，供整张量运算使用。
                if (t.tensor)
                {
                    v.extent = reg();
                    function->funcDef->argRegs.emplace_back(DataType::I32, v.extent);
                }
                declare(p->entry->getName(), v, p);
            }
        statement(sig.ast->body);
        // 课程样例允许“不使用返回值”的 int 函数落到末尾：诊断后补默认返回。
        if (!sawReturn && sig.result.base != DataType::VOID)
            std::cerr << "Warning: function " << name << " has no return; defaulting to zero\n";
        if (!terminated())
        {
            if (sig.result.tensor)
            {
                Graph graph(*function);
                if (std::find(graph.rpo.begin(), graph.rpo.end(), block->blockId) != graph.rpo.end())
                    fail(sig.ast, "tensor function must return on all reachable paths");
                emit(new RetInst(DataType::VOID));
                scopes.pop_back();
                sig.built = true;
                function  = nullptr;
                block     = nullptr;
                current   = nullptr;
                return;
            }
            emit(new RetInst(sig.result.base,
                sig.result.base == DataType::VOID  ? nullptr
                : sig.result.base == DataType::F32 ? static_cast<Operand*>(getImmeF32Operand(0))
                                                   : getImmeI32Operand(0)));
        }
        scopes.pop_back();
        sig.built = true;
        function  = nullptr;
        block     = nullptr;
        current   = nullptr;
    }
    // 每类语句只负责连接基本块；嵌套循环的 break/continue 用栈保存。
    void CheckedCodeGen::statement(A::StmtNode* n)
    {
        if (!n) return;
        if (auto s = dynamic_cast<A::BlockStmt*>(n))
        {
            scopes.emplace_back();
            if (s->stmts)
                for (auto child : *s->stmts) statement(child);
            scopes.pop_back();
        }
        else if (auto s = dynamic_cast<A::VarDeclStmt*>(n))
            variableDeclaration(s->decl, false);
        else if (auto s = dynamic_cast<A::ExprStmt*>(n))
        {
            if (s->expr) expression(s->expr);
        }
        else if (auto s = dynamic_cast<A::ReturnStmt*>(n))
        {
            sawReturn = true;
            if (!s->retExpr)
            {
                if (current->result.base != DataType::VOID) fail(n, "return value is missing");
                emit(new RetInst(DataType::VOID));
            }
            else
            {
                if (current->result.base == DataType::VOID) fail(n, "void function cannot return a value");
                auto v = expression(s->retExpr);
                if (current->result.tensor)
                {
                    copyTensor({current->result, returnBuffer}, v, n);
                    emit(new RetInst(DataType::VOID));
                }
                else
                {
                    v = cast(v, current->result.base, n);
                    emit(new RetInst(v.type.base, v.value));
                }
            }
        }
        else if (auto s = dynamic_cast<A::IfStmt*>(n))
        {
            auto yes = function->createBlock(), no = function->createBlock(), end = function->createBlock();
            condition(s->cond, yes, no);
            block = yes;
            statement(s->thenStmt);
            jump(end);
            block = no;
            statement(s->elseStmt);
            jump(end);
            block = end;
        }
        else if (auto s = dynamic_cast<A::WhileStmt*>(n))
        {
            auto test = function->createBlock(), body = function->createBlock(), end = function->createBlock();
            jump(test);
            block = test;
            condition(s->cond, body, end);
            loops.emplace_back(test, end);
            block = body;
            statement(s->body);
            jump(test);
            loops.pop_back();
            block = end;
        }
        else if (auto s = dynamic_cast<A::ForStmt*>(n))
        {
            scopes.emplace_back();
            statement(s->init);
            auto test = function->createBlock(), body = function->createBlock(), step = function->createBlock(),
                 end = function->createBlock();
            jump(test);
            block = test;
            condition(s->cond, body, end);
            loops.emplace_back(step, end);
            block = body;
            statement(s->body);
            jump(step);
            block = step;
            expression(s->step);
            jump(test);
            loops.pop_back();
            block = end;
            scopes.pop_back();
        }
        else if (dynamic_cast<A::BreakStmt*>(n) || dynamic_cast<A::ContinueStmt*>(n))
        {
            if (loops.empty()) fail(n, "break/continue outside loop");
            auto target = dynamic_cast<A::BreakStmt*>(n) ? loops.back().second : loops.back().first;
            emit(new BrUncondInst(getLabelOperand(target->blockId)));
        }
        else
            fail(n, "unsupported statement");
    }
    // && 和 || 的右边放到独立块，只有需要时才执行，保留副作用语义。
    void CheckedCodeGen::condition(A::ExprNode* n, Block* yes, Block* no)
    {
        if (auto x = dynamic_cast<A::BinaryExpr*>(n))
        {
            if (x->op == Op::AND || x->op == Op::OR)
            {
                auto next = function->createBlock();
                if (x->op == Op::AND)
                    condition(x->lhs, next, no);
                else
                    condition(x->lhs, yes, next);
                block = next;
                condition(x->rhs, yes, no);
                return;
            }
        }
        if (auto x = dynamic_cast<A::UnaryExpr*>(n); x && x->op == Op::NOT)
        {
            condition(x->expr, no, yes);
            return;
        }
        auto c = truth(expression(n), n);
        emit(new BrCondInst(c.value, getLabelOperand(yes->blockId), getLabelOperand(no->blockId)));
    }
}  // namespace Lab
