#include <backend/targets/riscv64/rv64_target.h>
#include <backend/target/registry.h>
#include "rv64_stack.h"

namespace BE::Targeting::RV64
{
    namespace
    {
        struct AutoRegister
        {
            // 李易洲2414107
            // 保留框架原有的三个命令行别名。
            AutoRegister()
            {
                BE::Targeting::TargetRegistry::registerTargetFactory("riscv64", []() { return new Target(); });
                BE::Targeting::TargetRegistry::registerTargetFactory("riscv", []() { return new Target(); });
                BE::Targeting::TargetRegistry::registerTargetFactory("rv64", []() { return new Target(); });
            }
        } s_auto_register;
    }

    // 李易洲2414107
    // -S 从这里进入。栈槽在选择指令前已经确定，可以直接从实验四 IR 输出汇编。
    // 框架的 MIR、DAG 和线性扫描是另一条可选实现路径，这里保留统一的 Target 接口。
    void Target::runPipeline(ME::Module* ir, BE::Module*, std::ostream* out)
    {
        Lab::RV64::generate(*ir, *out);
    }
}  // namespace BE::Targeting::RV64
