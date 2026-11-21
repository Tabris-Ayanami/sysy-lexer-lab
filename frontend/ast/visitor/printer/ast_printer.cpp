#include "ast_printer.h"
#include <frontend/symbol/symbol_entry.h>

namespace FE::AST
{
    void ASTPrinter::emitPrefix(std::ostream& os) const
    {
        // Cache indentation instead of issuing one stream operation per
        // ancestor for every node (long left-associative expressions are deep).
        os << prefix;
    }

    void ASTPrinter::emitHeader(std::ostream& os, const std::string& text) const
    {
        emitPrefix(os);
        os << text << "\n";
    }

    void ASTPrinter::emitNode(std::ostream& os, const std::string& text, const Node& node) const
    {
        if (!showTypes) { emitHeader(os, text); return; }  // 保持原 -parser 输出格式。
        std::string suffix;
        if (!node.attr.error.empty()) suffix = " [type error: " + node.attr.error + "]";
        else
        {
            suffix = " [type: " + node.attr.val.value.type->toString();
            for (int dim : node.attr.dims)
                suffix += dim == -1 ? "[]" : "[" + std::to_string(dim) + "]";
            suffix += "]";
        }
        emitHeader(os, text + suffix);
    }

    void ASTPrinter::pushLast(bool isLast)
    {
        if (!lastStack.empty()) prefix.replace(prefix.size() - 4, 4, lastStack.back() ? "    " : "|   ");
        lastStack.push_back(isLast);
        prefix += isLast ? "`-- " : "|-- ";
    }
    void ASTPrinter::popLast()
    {
        if (lastStack.empty()) return;
        lastStack.pop_back();
        prefix.resize(lastStack.size() * 4);
        if (!lastStack.empty()) prefix.replace(prefix.size() - 4, 4, lastStack.back() ? "`-- " : "|-- ");
    }

    void ASTPrinter::withChild(bool isLast, const std::function<void()>& fn)
    {
        pushLast(isLast);
        fn();
        popLast();
    }

    void ASTPrinter::visit(Root& node, std::ostream* os)
    {

        lastStack.clear();
        prefix.clear();
        emitNode(*os, "ASTree", node);

        auto* stmts = node.getStmts();
        if (!stmts) return;

        size_t cnt = stmts->size();
        for (size_t i = 0; i < cnt; ++i)
        {
            if (!(*stmts)[i]) continue;
            withChild(i + 1 == cnt, [&]() { apply(*this, *(*stmts)[i], os); });
        }
    }
}  // namespace FE::AST
