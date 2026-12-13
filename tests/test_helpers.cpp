#include "test_helpers.h"

#include <cassert>
#include <memory>

namespace cl::test
{
    namespace
    {
        class CompilerEnvironment final : public testing::Environment
        {
        public:
            void SetUp() override { vm_ = std::make_unique<VirtualMachine>(); }
            void TearDown() override { vm_.reset(); }

            ThreadState &thread() const
            {
                assert(vm_);
                return *vm_->get_default_thread();
            }

        private:
            std::unique_ptr<VirtualMachine> vm_;
        };

        // GoogleTest owns the environment. Only registration runs before main.
        CompilerEnvironment *const compiler_environment =
            static_cast<CompilerEnvironment *>(
                testing::AddGlobalTestEnvironment(new CompilerEnvironment));
    }  // namespace

    ThreadState &compiler_thread() { return compiler_environment->thread(); }
}  // namespace cl::test
