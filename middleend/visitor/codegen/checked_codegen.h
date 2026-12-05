#pragma once
#include <frontend/ast/ast.h>
#include <frontend/ast/expr.h>
#include <frontend/ast/stmt.h>
#include <middleend/module/ir_module.h>
#include <functional>
#include <optional>
#include <stdexcept>

// Lab 3 补齐：沿 AST 做静态检查，同时生成框架的 ME::Instruction。
// 检查失败抛出带行号的异常，main 不输出半成品 IR。
// 数组地址统一按“元素偏移”计算；shape 只用于类型检查和计算步长。
namespace Lab
{
    using namespace ME;
    namespace A = FE::AST;
    using Op    = A::Operator;
    struct Type
    {
        DataType         base = DataType::I32;
        std::vector<int> shape;
        bool             tensor = false;
        bool             scalar() const { return shape.empty(); }
    };
    struct Value
    {
        Type     type;
        Operand* value  = nullptr;  // 标量是数值，数组/张量是首元素地址。
        Operand* extent = nullptr;  // 张量形参第一维的运行期长度。
    };
    struct Variable
    {
        Type                  type;
        Operand*              address  = nullptr;
        bool                  readonly = false;
        std::vector<Operand*> constants;  // 只有 const 声明可在常量表达式中使用。
        Operand*              extent = nullptr;
    };
    struct Signature
    {
        Type              result;
        std::vector<Type> params;
        A::FuncDeclStmt*  ast      = nullptr;
        bool              building = false, built = false;
    };
    class CheckedCodeGen
    {
        Module&                                      module;
        Function*                                    function = nullptr;
        Block*                                       block    = nullptr;
        std::vector<std::map<std::string, Variable>> scopes;
        std::map<std::string, Signature>             signatures;
        std::vector<std::pair<Block*, Block*>>       loops;  // continue, break 的目的块。
        Signature*                                   current      = nullptr;
        Operand*                                     returnBuffer = nullptr;
        bool                                         sawReturn    = false;

      public:
        explicit CheckedCodeGen(Module& m) : module(m) { scopes.emplace_back(); }
        void run(A::Root& root);

      private:
        [[noreturn]] void         fail(A::Node* n, const std::string& message);
        Type                      typeOf(A::Type* t);
        Variable&                 lookup(A::Entry* entry, A::Node* n);
        void                      declare(const std::string& name, const Variable& v, A::Node* n);
        Operand*                  reg();
        void                      emit(Instruction* i);
        bool                      terminated() const;
        void                      jump(Block* target);
        Operand*                  allocate(const Type& t);
        Operand*                  element(Operand* base, DataType type, Operand* offset);
        Value                     load(Value address);
        Value                     cast(Value v, DataType target, A::Node* n);
        Value                     truth(Value v, A::Node* n);
        Value                     scalarBinary(Op op, Value a, Value b, A::Node* n);
        std::optional<Value>      constant(A::ExprNode* n);
        std::vector<int>          dimensions(std::vector<A::ExprNode*>* dims, bool param, A::Node* n);
        std::vector<A::ExprNode*> flatten(A::InitDecl* init, const std::vector<int>& dims);
        void                      variableDeclaration(A::VarDeclaration* n, bool global);
        void                      functionDefinition(const std::string& name);
        void                      statement(A::StmtNode* n);
        Value                     expression(A::ExprNode* n);
        Value                     address(A::LeftValExpr* n);
        Value                     call(A::CallExpr* n);
        void                      condition(A::ExprNode* n, Block* yes, Block* no);
        Value                     tensorBinary(Op op, Value a, Value b, A::Node* n);
        Operand*                  count(const Value& v);
        void                      countedLoop(Operand* end, const std::function<void(Operand*)>& body);
        void                      copyTensor(Value dst, Value src, A::Node* n);
        void                      sameShape(Value a, Value b, A::Node* n);
        void                      equalExtent(Operand* a, Operand* b, A::Node* n);
        void                      inferTensorReturn(Signature& sig);
    };
    // 供语法规则使用的两种静态张量基类型；维度仍存于声明节点。
    struct TensorType : A::Type
    {
        A::Type_t base;
        explicit TensorType(A::Type_t b) : base(b) {}
        std::string  toString() const override { return base == A::Type_t::INT ? "tensor int" : "tensor float"; }
        A::Type_t    getBaseType() const override { return base; }
        A::TypeGroup getTypeGroup() const override { return A::TypeGroup::BASIC; }
    };
    inline A::Type* tensorType(bool floating)
    {
        static TensorType ti(A::Type_t::INT), tf(A::Type_t::FLOAT);
        return floating ? &tf : &ti;
    }
}  // namespace Lab
