#ifndef CL_CLOVERLINT_SCANNER_COVERAGE_H
#define CL_CLOVERLINT_SCANNER_COVERAGE_H

namespace clang::tooling
{
    class ClangTool;
}

namespace cloverlint
{
    int check_scanner_coverage(clang::tooling::ClangTool &tool);
}

#endif
