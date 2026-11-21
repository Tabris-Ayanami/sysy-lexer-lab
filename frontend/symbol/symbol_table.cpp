#include <frontend/symbol/symbol_table.h>

namespace FE::Sym
{
    void SymTable::reset_impl()
    {
        scopes.clear();         // 清掉上一个编译单元的记录。
        scopes.emplace_back();  // 第 0 层是全局作用域。
    }

    void SymTable::enterScope_impl() { scopes.emplace_back(); }  // 进入 {}。

    void SymTable::exitScope_impl() { scopes.pop_back(); }  // 离开 {}。

    void SymTable::addSymbol_impl(Entry* entry, FE::AST::VarAttr& attr)
    {
        scopes.back().emplace(entry, attr);  // 重名由检查器报告，保留原声明。
    }

    FE::AST::VarAttr* SymTable::getSymbol_impl(Entry* entry)
    {
        for (auto it = scopes.rbegin(); it != scopes.rend(); ++it)
        {
            auto found = it->find(entry);  // 从内向外找，内部同名变量优先。
            if (found != it->end()) return &found->second;
        }
        return nullptr;
    }

    bool SymTable::containsHere(Entry* entry) const { return scopes.back().count(entry) != 0; }
    bool SymTable::isGlobalScope_impl() { return scopes.size() == 1; }

    int SymTable::getScopeDepth_impl() { return static_cast<int>(scopes.size()) - 1; }
}  // namespace FE::Sym
