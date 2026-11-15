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
        *os << "ASTree\n";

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
