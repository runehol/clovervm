#include "format.h"

#include <nlohmann/json.hpp>

#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

int main(int argc, char **argv)
{
    using namespace cl::jit::allocation::differential;
    try
    {
        if(argc != 2)
            throw std::runtime_error("expected one allocation problem file");
        std::ifstream file(argv[1], std::ios::binary);
        if(!file)
            throw std::runtime_error("cannot open input file");
        std::string text;
        char buffer[8192];
        while(file.read(buffer, sizeof(buffer)) || file.gcount())
            text.append(buffer, static_cast<size_t>(file.gcount()));
        if(file.bad() || !file.eof())
            throw std::runtime_error("cannot read input file");

        const Problem problem = parse_problem(text);
        const bool result = feasible(problem.target, problem.scan);
        std::cout << nlohmann::json{{"feasible", result}} << std::endl;
        if(!std::cout)
            throw std::runtime_error("cannot write result");
        return 0;
    }
    catch(const FormatError &e)
    {
        std::cerr << "allocator_cpp: " << e.what() << '\n';
        return 1;
    }
    catch(const std::exception &e)
    {
        std::cerr << "allocator_cpp: " << e.what() << '\n';
        return 2;
    }
}
