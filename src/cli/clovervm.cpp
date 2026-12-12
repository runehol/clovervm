#include <clocale>
#include <clovervm/clovervm.h>
#include <cxxopts.hpp>
#include <iostream>
#include <locale>
#include <string>
#include <string_view>
#include <vector>

#include "build_config.h"

namespace
{
    struct MissingCommand
    {
    };

    struct CommandLine
    {
        bool print_bytecode = false;
        bool trace_instructions = false;
        bool show_help = false;
        bool show_version = false;
        int command_args_index = 0;
        std::string command;
        std::string source_file;
        int script_index = 0;
    };

    CommandLine parse_command_line(int argc, const char *argv[],
                                   cxxopts::Options &options)
    {
        options.add_options()("h,help", "Print help and exit")(
            "V,version", "Print version and exit")(
            "print-bytecode", "Print bytecode before execution")(
            "trace-instructions", "Trace interpreter instructions")(
            "c", "Program passed in as a string", cxxopts::value<std::string>(),
            "COMMAND")("source_file", "Python source file",
                       cxxopts::value<std::vector<std::string>>(), "FILE");
        options.parse_positional({"source_file"});
        options.positional_help("[-c COMMAND | FILE] [ARG ...]");

        // Only the launcher prefix belongs to cxxopts. The command source
        // can itself look like an option, including "--".
        int prefix_argc = argc;
        int script_index = argc;
        int command_index = 0;
        for(int index = 1; index < argc; ++index)
        {
            const std::string_view token(argv[index]);
            if(token == "--source_file" || token.starts_with("--source_file="))
            {
                // Preserve the legacy named spelling of the file operand.
                break;
            }
            if(token.starts_with('-') && !token.starts_with("--") &&
               token.find('c') != std::string_view::npos)
            {
                // Leave grouped flags such as -hc to cxxopts, including
                // any following token consumed as their argument.
                if(token.starts_with("-c"))
                {
                    command_index = index;
                    prefix_argc = index;
                }
                break;
            }
            if(token == "--" || token == "-" || !token.starts_with('-'))
            {
                prefix_argc = index + 1;
                script_index = token == "--" ? index + 1 : index;
                break;
            }
        }
        cxxopts::ParseResult result = options.parse(prefix_argc, argv);
        const bool has_script =
            script_index < argc && argv[script_index][0] != '\0';
        if(script_index < argc && !has_script && prefix_argc < argc)
        {
            // Keep legacy parsing for empty file operands.
            result = options.parse(argc, argv);
        }

        CommandLine command_line;
        command_line.print_bytecode = result.count("print-bytecode") != 0;
        command_line.trace_instructions =
            result.count("trace-instructions") != 0;
        command_line.show_help = result.count("help") != 0;
        command_line.show_version = result.count("version") != 0;

        if(command_index != 0)
        {
            const char *source = argv[command_index] + 2;
            int tail = command_index + 1;
            if(*source == '\0')
            {
                if(tail == argc)
                    throw MissingCommand{};
                source = argv[tail++];
            }
            command_line.command = source;
            command_line.command_args_index = tail;
        }
        else if(result.count("c") != 0)
        {
            // Legacy named file or grouped short options parsed by cxxopts.
            command_line.command_args_index = argc;
            command_line.command = result["c"].as<std::string>();
        }

        if(has_script)
        {
            command_line.script_index = script_index;
            command_line.source_file = argv[script_index];
        }
        else if(result.count("source_file") != 0)
        {
            const std::vector<std::string> source_files =
                result["source_file"].as<std::vector<std::string>>();
            if(source_files.size() > 1)
            {
                throw cxxopts::exceptions::exception(
                    "only one source file is supported");
            }
            command_line.source_file = source_files.front();
        }

        if(command_line.command_args_index != 0 &&
           !command_line.source_file.empty())
        {
            throw cxxopts::exceptions::exception(
                "cannot specify both -c and a source file");
        }

        return command_line;
    }

}  // namespace

int main(int argc, const char *argv[])
{
    std::setlocale(LC_CTYPE, "");
    std::locale::global(std::locale(""));
    std::wcout.imbue(std::locale());
    std::wcerr.imbue(std::locale());

    cxxopts::Options options("clovervm", "A Python VM");
    CommandLine command_line;
    try
    {
        command_line = parse_command_line(argc, argv, options);
    }
    catch(const MissingCommand &)
    {
        std::cerr << "Argument expected for the -c option\n";
        return 2;
    }
    catch(const cxxopts::exceptions::exception &err)
    {
        std::cerr << "clovervm: " << err.what()
                  << "\nTry 'clovervm --help' for more information.\n";
        return 1;
    }

    if(command_line.show_help)
    {
        std::cout << options.help() << "\n";
        return 0;
    }

    if(command_line.show_version)
    {
        std::cout << "clovervm " << CL_VERSION << "\n";
        return 0;
    }

    clover_vm_config config;
    clover_vm_config_init(&config);
    config.signal_policy = CLOVER_SIGNALS_INSTALL;
    config.system_exit_output = CLOVER_SYSTEM_EXIT_REPORT;
    std::vector<const char *> command_argv;
    if(command_line.command_args_index != 0)
    {
        command_argv.reserve(argc - command_line.command_args_index + 1);
        command_argv.push_back("-c");
        command_argv.insert(command_argv.end(),
                            argv + command_line.command_args_index,
                            argv + argc);
        config.argc = command_argv.size();
        config.argv = command_argv.data();
    }
    else if(command_line.script_index != 0)
    {
        config.argc = static_cast<size_t>(argc - command_line.script_index);
        config.argv = argv + command_line.script_index;
    }

    if(command_line.command_args_index == 0 && command_line.source_file.empty())
    {
        clover_vm *vm = clover_vm_new(&config);
        if(vm == nullptr)
        {
            std::cerr << "failed to create clover VM\n";
            return 1;
        }
        clover_vm_set_trace_instructions(vm, command_line.trace_instructions);
        clover_status status =
            clover_vm_run_interactive(vm, command_line.print_bytecode);
        clover_vm_destroy(vm);
        return status == CLOVER_STATUS_OK ? 0 : 1;
    }

    clover_vm *vm = clover_vm_new(&config);
    if(vm == nullptr)
    {
        std::cerr << "failed to create clover VM\n";
        return 1;
    }
    clover_vm_set_trace_instructions(vm, command_line.trace_instructions);
    int exit_code;
    if(command_line.command_args_index != 0)
        clover_vm_run_string(vm, command_line.command.c_str(),
                             command_line.print_bytecode, &exit_code);
    else
        clover_vm_run_file(vm, command_line.source_file.c_str(),
                           command_line.print_bytecode, &exit_code);
    clover_vm_destroy(vm);
    return exit_code;
}
