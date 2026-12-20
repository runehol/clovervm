#include "runner.h"

#include "runtime/virtual_machine.h"

#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

int main(int argc, char **argv)
{
    using namespace cl::jit::differential;
    try
    {
        if(argc != 2)
            throw std::runtime_error("expected one input fixture file");
        std::ifstream file(argv[1], std::ios::binary);
        if(!file)
            throw std::runtime_error("cannot open input file");
        std::string text;
        char buffer[8192];
        while(file.read(buffer, sizeof(buffer)) || file.gcount())
            text.append(buffer, static_cast<size_t>(file.gcount()));
        if(file.bad() || !file.eof())
            throw std::runtime_error("cannot read input file");
        const auto fixture = parse_fixture(text);
        auto vm = std::make_unique<cl::VirtualMachine>();
        auto result = run_fixture(*vm->get_default_thread(), fixture);
        std::cout << result << std::endl;
        if(!std::cout)
            throw std::runtime_error("cannot write result");
        return 0;
    }
    catch(const std::exception &e)
    {
        std::cerr << "materializer_cpp: " << e.what() << '\n';
        return 1;
    }
}
