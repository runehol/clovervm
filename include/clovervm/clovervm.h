#ifndef CLOVERVM_CLOVERVM_H
#define CLOVERVM_CLOVERVM_H

#include <stddef.h>

#ifdef _WIN32
#ifdef CLOVERVM_BUILDING_SHARED
#define CL_EXPORT __declspec(dllexport)
#else
#define CL_EXPORT __declspec(dllimport)
#endif
#else
#define CL_EXPORT __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C"
{
#endif

    typedef enum clover_status
    {
        CLOVER_STATUS_OK = 0,
        CLOVER_STATUS_ERROR = -1,
    } clover_status;

    typedef struct clover_vm clover_vm;

    typedef enum clover_signal_policy
    {
        CLOVER_SIGNALS_LEAVE_UNCHANGED = 0,
        CLOVER_SIGNALS_INSTALL = 1,
    } clover_signal_policy;

    typedef enum clover_system_exit_output
    {
        CLOVER_SYSTEM_EXIT_SILENT = 0,
        CLOVER_SYSTEM_EXIT_REPORT = 1,
    } clover_system_exit_output;

    typedef struct clover_vm_config
    {
        clover_signal_policy signal_policy;
        // The exact UTF-8 entries for sys.argv, including element zero.
        // A zero count selects the default [""] and ignores argv.
        size_t argc;
        const char *const *argv;
        // Reporting uses the process signal disposition, including SIGPIPE.
        clover_system_exit_output system_exit_output;
    } clover_vm_config;

    // Defaults to leaving signals unchanged, using the default sys.argv and
    // handling SystemExit silently.
    CL_EXPORT void clover_vm_config_init(clover_vm_config *config);
    // Configuration and argument strings are borrowed only for this call.
    // With a positive count, argv and each counted entry must be non-null.
    // Invalid configuration or signal setup failure returns null before
    // constructing the VM.
    CL_EXPORT clover_vm *clover_vm_new(const clover_vm_config *config);
    // After execution has stopped, attempt to flush the current standard
    // output streams before releasing the VM. Flush failures are ignored.
    CL_EXPORT void clover_vm_destroy(clover_vm *vm);
    CL_EXPORT void clover_vm_set_trace_instructions(clover_vm *vm, int enabled);
    // A non-null exit_code receives 0 on normal completion, the mapped code
    // for an uncaught SystemExit, or 1 on failure. SystemExit counts as
    // successful completion. A null pointer skips reading SystemExit.code
    // unless reporting is enabled.
    CL_EXPORT clover_status clover_vm_run_file(clover_vm *vm, const char *path,
                                               int print_bytecode,
                                               int *exit_code);
    CL_EXPORT clover_status clover_vm_run_string(clover_vm *vm,
                                                 const char *source,
                                                 int print_bytecode,
                                                 int *exit_code);
    CL_EXPORT clover_status clover_vm_run_interactive(clover_vm *vm,
                                                      int print_bytecode);

#ifdef __cplusplus
}
#endif

#endif  // CLOVERVM_CLOVERVM_H
