#include "ast_printer.h"
#include <frontend/symbol/symbol_entry.h>

namespace FE::AST
{
    void ASTPrinter::visit(ExprStmt& node, std::ostream* os)
    {

        emitNode(*os, std::string("ExprStmt line: ") + std::to_string(node.line_num), node);
        if (!node.expr) return;
        withChild(true, [&]() { apply(*this, *node.expr, os); });
    }

    void ASTPrinter::visit(FuncDeclStmt& node, std::ostream* os)
    {
        std::string sig = std::string("FuncDecl ") + node.entry->getName() + "(";
        bool hasDimensionExpression = false;
        if (node.params && !node.params->empty())
        {
            bool first = true;
            for (auto* p : *node.params)
            {
                if (!p) continue;
                if (!first) sig += ", ";
                first = false;

                std::string paramStr = p->type->toString();
                paramStr += " ";
                paramStr += p->entry->getName();

                if (p->dims)
                {
                    for (size_t j = 0; j < p->dims->size(); ++j)
                    {
                        ExprNode* dimExpr = (*p->dims)[j];
                        auto* lit = dynamic_cast<LiteralExpr*>(dimExpr);
                        if (lit && lit->literal.type == intType)
                        {
                            int v = lit->literal.getInt();
                            paramStr += v < 0 ? "[]" : "[" + std::to_string(v) + "]";
                        }
                        else
                        {
                            paramStr += "[expr]";
                            hasDimensionExpression = true;
                        }
                    }
                }

                sig += paramStr;
            }
        }
        sig += ") -> ";
        sig += node.retType->toString();
        sig += ", line: ";
        sig += std::to_string(node.line_num);
        emitNode(*os, sig, node);

        // Dimensions are arbitrary expression nodes before Lab3 constant
        // evaluation. Print their real subtrees; never downcast them blindly.
        // Preserve the framework's compact format for literal-only parameters.
        if (hasDimensionExpression || (showTypes && node.params && !node.params->empty()))
        {
            withChild(node.body == nullptr, [&]() {
                emitHeader(*os, "Parameters:");
                for (size_t i = 0; i < node.params->size(); ++i)
                    withChild(i + 1 == node.params->size(), [&]() { apply(*this, *(*node.params)[i], os); });
            });
        }
        if (node.body) withChild(true, [&]() { apply(*this, *node.body, os); });
    }

    void ASTPrinter::visit(VarDeclStmt& node, std::ostream* os)
    {

        emitNode(*os, "VarDeclStmt", node);
        if (!node.decl) return;
        withChild(true, [&]() { apply(*this, *node.decl, os); });
    }

    void ASTPrinter::visit(BlockStmt& node, std::ostream* os)
    {

        emitNode(*os, std::string("BlockStmt, line: ") + std::to_string(node.line_num), node);
        if (!node.stmts) return;
        size_t cnt = node.stmts->size();
        for (size_t i = 0; i < cnt; ++i)
        {
            auto* stmt = (*node.stmts)[i];
            if (!stmt) continue;
            withChild(i + 1 == cnt, [&]() { apply(*this, *stmt, os); });
        }
    }

    void ASTPrinter::visit(ReturnStmt& node, std::ostream* os)
    {

        emitNode(*os, "ReturnStmt", node);
        if (!node.retExpr) return;
        withChild(true, [&]() { apply(*this, *node.retExpr, os); });
    }

    void ASTPrinter::visit(WhileStmt& node, std::ostream* os)
    {

        emitNode(*os, "WhileStmt", node);
        if (node.cond)
        {
            withChild(false, [&]() {
                emitHeader(*os, "Condition:");
                withChild(true, [&]() { apply(*this, *node.cond, os); });
            });
        }
        if (node.body)
        {
            withChild(true, [&]() {
                emitHeader(*os, "Body:");
                withChild(true, [&]() { apply(*this, *node.body, os); });
            });
        }
    }

    void ASTPrinter::visit(IfStmt& node, std::ostream* os)
    {

        emitNode(*os, "IfStmt", node);
        if (node.cond)
        {
            withChild(false, [&]() {
                emitHeader(*os, "Condition:");
                withChild(true, [&]() { apply(*this, *node.cond, os); });
            });
        }
        if (node.thenStmt)
        {
            withChild(false, [&]() {
                emitHeader(*os, "Then:");
                withChild(true, [&]() { apply(*this, *node.thenStmt, os); });
            });
        }
        if (node.elseStmt)
        {
            withChild(true, [&]() {
                emitHeader(*os, "Else:");
                withChild(true, [&]() { apply(*this, *node.elseStmt, os); });
            });
        }
    }

    void ASTPrinter::visit(BreakStmt& node, std::ostream* os)
    {
        (void)node;

        emitNode(*os, "BreakStmt", node);
    }

    void ASTPrinter::visit(ContinueStmt& node, std::ostream* os)
    {
        (void)node;

        emitNode(*os, "ContinueStmt", node);
    }

    void ASTPrinter::visit(ForStmt& node, std::ostream* os)
    {

        emitNode(*os, std::string("ForStmt, line: ") + std::to_string(node.line_num), node);

        if (node.init)
        {
            withChild(false, [&]() {
                emitHeader(*os, "Init:");
                withChild(true, [&]() { apply(*this, *node.init, os); });
            });
        }
        if (node.cond)
        {
            withChild(false, [&]() {
                emitHeader(*os, "Condition:");
                withChild(true, [&]() { apply(*this, *node.cond, os); });
            });
        }
        if (node.step)
        {
            withChild(false, [&]() {
                emitHeader(*os, "Step:");
                withChild(true, [&]() { apply(*this, *node.step, os); });
            });
        }
        if (node.body)
        {
            withChild(true, [&]() {
                emitHeader(*os, "Body:");
                withChild(true, [&]() { apply(*this, *node.body, os); });
            });
        }
    }
}  // namespace FE::AST
