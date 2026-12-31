file(MAKE_DIRECTORY "${TEST_DIR}")
file(WRITE "${TEST_DIR}/plain.py" [=[
import sys
assert sys.argv == ['plain.py']
assert sys.orig_argv == ['']
print('plain')
]=])
file(WRITE "${TEST_DIR}/show, argv.py" [=[
import sys
assert sys.argv == ['./show, argv.py', '--help', '--version', '-c',
                    '--trace-instructions', '--', '--unknown', 'two words',
                    '', 'a,b', 'a;b', 'café', '😀']
print('script ran')
]=])
file(WRITE "${TEST_DIR}/-dash.py" [=[
import sys
assert sys.argv == ['-dash.py', '--', '-']
print('dash')
]=])
file(WRITE "${TEST_DIR}/bytecode.py" [=[
import sys
assert sys.argv == ['bytecode.py', '--help']
]=])

function(expect_cli name expected_status expected_stdout expected_stderr)
    execute_process(
        COMMAND "${RUNNER}" ${ARGN}
        WORKING_DIRECTORY "${TEST_DIR}"
        RESULT_VARIABLE status OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr
        TIMEOUT 15)
    if(NOT status STREQUAL expected_status OR
       NOT stdout MATCHES "${expected_stdout}" OR
       NOT stderr MATCHES "${expected_stderr}")
        message(FATAL_ERROR "${name} failed (${status})\nstdout: ${stdout}\nstderr: ${stderr}")
    endif()
endfunction()

expect_cli(script-only 0 "^plain\n$" "^$" plain.py)
expect_cli(end-of-options 0 "^dash\n$" "^$" -- -dash.py -- -)
expect_cli(vm-option 0 "^Code object:" "^$" --print-bytecode bytecode.py --help)
expect_cli(launcher-help 0 "Usage:" "^$" --help plain.py)
expect_cli(launcher-version 0 "^clovervm " "^$" --version plain.py)

set(pathlib_project "${TEST_DIR}/pathlib-project")
file(MAKE_DIRECTORY "${pathlib_project}/scripts" "${pathlib_project}/nested/dir")
file(REMOVE "${pathlib_project}/missing" "${pathlib_project}/absent.dat"
    "${pathlib_project}/hardlink")
file(REMOVE "${pathlib_project}/nested/dir/first" "${pathlib_project}/nested/dir/second"
    "${pathlib_project}/nested/dir/renamed")
configure_file("${CMAKE_CURRENT_LIST_DIR}/pathlib_filesystem.py"
    "${pathlib_project}/scripts/pathlib_filesystem.py" COPYONLY)
file(WRITE "${pathlib_project}/LOGICS.md" "café\r\nnext\rlast\n")
file(CREATE_LINK "${pathlib_project}/LOGICS.md" "${pathlib_project}/hardlink")
string(ASCII 255 invalid_utf8)
file(WRITE "${pathlib_project}/invalid.txt" "${invalid_utf8}")
string(REPEAT "./" 160 long_link_prefix)
file(CREATE_LINK "pathlib-project/scripts/pathlib_filesystem.py"
    "${TEST_DIR}/pathlib-check.py" SYMBOLIC)
file(CREATE_LINK "nested/dir" "${pathlib_project}/relative" SYMBOLIC)
file(CREATE_LINK "${pathlib_project}/LOGICS.md" "${pathlib_project}/absolute" SYMBOLIC)
file(CREATE_LINK "${long_link_prefix}LOGICS.md" "${pathlib_project}/long" SYMBOLIC)
file(CREATE_LINK "missing" "${pathlib_project}/dangling" SYMBOLIC)
file(CREATE_LINK "cycle" "${pathlib_project}/cycle" SYMBOLIC)
file(CREATE_LINK "LOGICS.md/" "${pathlib_project}/trailing" SYMBOLIC)
file(CREATE_LINK "nested/dir" "${pathlib_project}/mutation-dir-link" SYMBOLIC)
file(CREATE_LINK "missing-mutation-target" "${pathlib_project}/mutation-dangling" SYMBOLIC)
expect_cli(pathlib-filesystem 0 "^$" "^$" pathlib-check.py)

expect_cli(unknown-launcher-option 1 "^$" "launcher-unknown" --launcher-unknown plain.py)
expect_cli(command 0 "^command\n$" "^$" -c
    "import sys\nassert sys.argv == ['-c']\nassert sys.orig_argv == ['']\nprint('command')")
expect_cli(attached-command 0 "^attached\n$" "^$"
    "-cimport sys\nassert sys.argv == ['-c', '--help', 'extra']\nprint('attached')" --help extra)
expect_cli(command-with-operand 0 "^extra\n$" "^$" -c "import sys\nprint(sys.argv[1])" extra)
expect_cli(command-with-option 0 "^Code object:" "^$" --print-bytecode -c "pass")
expect_cli(command-help 0 "Usage:" "^$" --help -c "print('unused')")
expect_cli(grouped-command-help 0 "Usage:" "^$" -hc -c)
expect_cli(command-missing 2 "^$" "Argument expected for the -c option" -c)
expect_cli(command-dash-source 1 "^$" "SyntaxError:" -c --)
expect_cli(missing-named-file 1 "^$" "missing an argument" --source_file)
file(WRITE "${TEST_DIR}/-c" "import sys\nassert sys.argv == ['-c', 'arg']\nprint('file')\n")
expect_cli(command-after-delimiter 0 "^file\n$" "^$" -- -c arg)

# Pass arguments directly so CMake preserves empty strings and semicolons.
execute_process(
    COMMAND "${RUNNER}" -c "" --help
    WORKING_DIRECTORY "${TEST_DIR}"
    RESULT_VARIABLE status OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr
    TIMEOUT 15)
if(NOT status STREQUAL "0" OR NOT stdout STREQUAL "" OR NOT stderr STREQUAL "")
    message(FATAL_ERROR "empty command failed (${status})\nstdout: ${stdout}\nstderr: ${stderr}")
endif()

set(argv_command [=[
import sys
assert sys.argv == ['-c', '--flag', 'value', '', '--', '--help', '--version',
                    '-c', '--trace-instructions', '--source_file', 'two words',
                    'a,b', 'a;b', 'café', '😀', '']
print('command ran')
]=])
execute_process(
    COMMAND "${RUNNER}" -c "${argv_command}" --flag value "" -- --help --version
        -c --trace-instructions --source_file "two words" "a,b" "a;b" "café" "😀" ""
    WORKING_DIRECTORY "${TEST_DIR}"
    RESULT_VARIABLE status OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr
    TIMEOUT 15)
if(NOT status STREQUAL "0" OR NOT stdout STREQUAL "command ran\n" OR
   NOT stderr STREQUAL "")
    message(FATAL_ERROR "command arguments failed (${status})\nstdout: ${stdout}\nstderr: ${stderr}")
endif()

set(continued_source [=[x = 1 + \
  2
print(x)
]=])
file(WRITE "${TEST_DIR}/continued.py" "${continued_source}")
expect_cli(script-line-continuation 0 "^3\n$" "^$" continued.py)
expect_cli(command-line-continuation 0 "^3\n$" "^$" -c "${continued_source}")

string(ASCII 92 backslash)
expect_cli(command-line-continuation-location 1 "^$"
    "SyntaxError: .*line 2, column 3" -c "x = 1 + ${backslash}\r\n  )")
expect_cli(command-invalid-line-continuation 1 "^$"
    "SyntaxError: unexpected character after line continuation character .*line 1, column 10"
    -c "x = 1 + ${backslash} # comment\n2")
expect_cli(command-line-continuation-eof 1 "^$"
    "SyntaxError: unexpected EOF while parsing .*line 1, column 8"
    -c "x = 1 ${backslash}\n")

file(MAKE_DIRECTORY "${TEST_DIR}/nested")
file(WRITE "${TEST_DIR}/nested/argparse_demo.py" [=[
import argparse

parser = argparse.ArgumentParser()
parser.add_argument("--count", type=int, help="number of runs")
parser.add_argument("name")
args = parser.parse_args()
print(args.name, args.count)
]=])
set(argparse_usage "^usage: argparse_demo[.]py \\[-h\\] \\[--count COUNT\\] name\n")
expect_cli(argparse-script-argv 0 "^two words 3\n$" "^$"
    nested/argparse_demo.py --count 3 "two words")
foreach(help_flag IN ITEMS -h --help)
    expect_cli(argparse-help-${help_flag} 0
        "${argparse_usage}\npositional arguments:\n  name\n\noptions:\n  -h, --help +show this help message and exit\n  --count COUNT +number of runs\n$"
        "^$" nested/argparse_demo.py ${help_flag})
endforeach()
expect_cli(argparse-required 2 "^$"
    "${argparse_usage}argparse_demo[.]py: error: the following arguments are required: name\n$"
    nested/argparse_demo.py)
expect_cli(argparse-invalid-value 2 "^$"
    "${argparse_usage}argparse_demo[.]py: error: argument --count: invalid int value: 'bad'\n$"
    nested/argparse_demo.py --count bad name)
expect_cli(argparse-extra 2 "^$"
    "${argparse_usage}argparse_demo[.]py: error: unrecognized arguments: --extra\n$"
    nested/argparse_demo.py name --extra)

file(WRITE "${TEST_DIR}/system_exit.py" [=[
import sys
try:
    sys.exit(7)
finally:
    print('cleanup', end='')
]=])
expect_cli(script-system-exit 7 "^cleanup$" "^$" system_exit.py)
expect_cli(command-system-exit-default 0 "^$" "^$" -c "import sys\nsys.exit()")
expect_cli(command-system-exit-negative 255 "^$" "^$" -c "raise SystemExit(-1)")
expect_cli(command-system-exit-message 1 "^$" "^message\n$" -c "raise SystemExit('message')")
expect_cli(command-system-exit-redirected 1 "^message\n$" "^$" -c
    "import sys\nsys.stderr = sys.stdout\nraise SystemExit('message')")
expect_cli(command-system-exit-fallback 1 "^$" "^café\n$" -c
    "import sys\nsys.stderr = None\nraise SystemExit('caf\\u00e9')")
expect_cli(command-system-exit-fallback-invalid-unicode 1 "^$" "^\n$" -c
    "import sys\nsys.stderr = None\nraise SystemExit(chr(55296))")
expect_cli(command-system-exit-str-descriptor 1 "^$" "^message\n$" -c
    "class Payload:\n @staticmethod\n def __str__(): return 'message'\nraise SystemExit(Payload())")
expect_cli(command-system-exit-failed-conversion 1 "^$" "^\n$" -c
    "class Payload:\n def __str__(self): raise ValueError\nraise SystemExit(Payload())")
expect_cli(command-unhandled-exception 1 "^$" "^ValueError: failure\n$" -c
    "raise ValueError('failure')")

file(WRITE "${TEST_DIR}/rebind_output.py" [=[
import sys
from io import StringIO

sys.stdout.write('out')
sys.stderr.write('err')
sys.stdout = StringIO()
sys.stderr = StringIO()
if sys.argv[1:]:
    sys.__stdout__ = None
    sys.__stderr__ = None
]=])
expect_cli(rebind-output 0 "^out$" "^err$" rebind_output.py)
expect_cli(rebind-output-and-backups 0 "^out$" "^err$" rebind_output.py clear-backups)

file(WRITE "${TEST_DIR}/alias_output.py" [=[
import sys

out = sys.stdout
err = sys.stderr
original_flush = out.flush

def flush():
    err.write('flush')
    original_flush()
    raise SystemExit(9)

out.write('out')
out.flush = flush
sys.stderr = out
]=])
expect_cli(alias-output 0 "^out$" "^flush$" alias_output.py)

file(WRITE "${TEST_DIR}/closed_and_missing_output.py" [=[
import sys
from io import StringIO

sys.stdout.write('out')
sys.stderr.write('err')
sys.stdout = StringIO()
sys.stdout.close()
del sys.stderr
]=])
expect_cli(closed-and-missing-output 0 "^out$" "^err$" closed_and_missing_output.py)

execute_process(
    COMMAND "${RUNNER}" -c "print('buffered', end='')\nraise SystemExit('message')"
    WORKING_DIRECTORY "${TEST_DIR}"
    RESULT_VARIABLE status OUTPUT_VARIABLE merged ERROR_VARIABLE merged
    TIMEOUT 15)
if(NOT status STREQUAL "1" OR NOT merged STREQUAL "message\nbuffered")
    message(FATAL_ERROR "SystemExit output ordering failed (${status})\noutput: ${merged}")
endif()

# Pass each argument directly to preserve the empty entry and the semicolon.
execute_process(
    COMMAND "${RUNNER}" "./show, argv.py" --help --version -c
        --trace-instructions -- --unknown "two words" "" "a,b" "a;b" "café" "😀"
    WORKING_DIRECTORY "${TEST_DIR}"
    RESULT_VARIABLE status OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr
    TIMEOUT 15)
if(NOT status STREQUAL "0" OR NOT stdout STREQUAL "script ran\n" OR
   NOT stderr STREQUAL "")
    message(FATAL_ERROR "script arguments failed (${status})\nstdout: ${stdout}\nstderr: ${stderr}")
endif()

file(WRITE "${TEST_DIR}/repl-input.txt" [=[
import sys; assert sys.argv == ['']; _ = sys.stdout.write('interactive\n')
]=])
execute_process(
    COMMAND "${RUNNER}"
    WORKING_DIRECTORY "${TEST_DIR}"
    INPUT_FILE "${TEST_DIR}/repl-input.txt"
    RESULT_VARIABLE status OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr
    TIMEOUT 15)
if(NOT status STREQUAL "0" OR NOT stdout MATCHES ">>> interactive\n" OR
   NOT stderr STREQUAL "")
    message(FATAL_ERROR "interactive mode failed (${status})\nstdout: ${stdout}\nstderr: ${stderr}")
endif()

function(expect_repl name input expected_output)
    file(WRITE "${TEST_DIR}/${name}.txt" "${input}")
    execute_process(
        COMMAND "${RUNNER}" ${ARGN}
        WORKING_DIRECTORY "${TEST_DIR}"
        INPUT_FILE "${TEST_DIR}/${name}.txt"
        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output
        TIMEOUT 15)
    if(NOT status STREQUAL "0" OR NOT output MATCHES "${expected_output}")
        message(FATAL_ERROR "${name} failed (${status})\noutput: ${output}")
    endif()
endfunction()

set(continuation_prompt "[.][.][.] ")
expect_repl(repl-incompatible-string-prefix
    "ub'''a\n42\n"
    "^>>> SyntaxError: 'u' and 'b' prefixes are incompatible at offset 0 [(]line 1, column 1[)][^\n]*\n>>> 42\n>>> \n$")
expect_repl(repl-line-continuation
    "x = 1 + ${backslash}\n  2\nx\n"
    "^>>> ${continuation_prompt}>>> 3\n>>> \n$")
expect_repl(repl-not-in-continuation
    "print(1 not ${backslash}\nin [2])\n42\n"
    "^>>> ${continuation_prompt}True\n>>> 42\n>>> \n$")
expect_repl(repl-keyword-boundary-continuation
    "print(1, 2, sep=\":\", ${backslash}\nend=\"!\")\n42\n"
    "^>>> ${continuation_prompt}1:2!>>> 42\n>>> \n$")
expect_repl(repl-keyword-name-continuation
    "print(1, 2, sep=\":\", end${backslash}\n=\"!\")\n42\n"
    "^>>> ${continuation_prompt}1:2!>>> 42\n>>> \n$")
expect_repl(repl-invalid-keyword-join
    "f(x=1, y${backslash}#bad\n42\n"
    "^>>> SyntaxError: unexpected character after line continuation character .*line 1, column 10[^\n]*\n>>> 42\n>>> \n$")
expect_repl(repl-positional-after-keyword
    "f(x=1, y${backslash}\n + 1)\n42\n"
    "^>>> ${continuation_prompt}SyntaxError: positional argument follows keyword argument\n>>> 42\n>>> \n$")
expect_repl(repl-positional-only-continuation
    "def f(x, /\n): print(x)\nf(7)\n"
    "^>>> ${continuation_prompt}>>> 7\n>>> \n$")
expect_repl(repl-kwargs-comma-continuation
    "print((lambda **kw,${backslash}\n: 7)())\n42\n"
    "^>>> ${continuation_prompt}7\n>>> 42\n>>> \n$")
expect_repl(repl-parameter-default-continuation
    "def f(x=1, y${backslash}\n=7): print(y)\nf()\n"
    "^>>> ${continuation_prompt}>>> 7\n>>> \n$")
expect_repl(repl-invalid-parameter-join
    "def f(x=1, y${backslash}#bad\n42\n"
    "^>>> SyntaxError: unexpected character after line continuation character .*line 1, column 14[^\n]*\n>>> 42\n>>> \n$")
expect_repl(repl-del-target-continuation
    "x = [9]\ndel (x or [])${backslash}\n[0]\nx\n"
    "^>>> >>> ${continuation_prompt}>>> \\[\\]\n>>> \n$")
expect_repl(repl-with-target-continuation
    "import io\nwith io.StringIO() as [1]${backslash}\n[0]: print(7)\n42\n"
    "^>>> >>> ${continuation_prompt}7\n>>> 42\n>>> \n$")
expect_repl(repl-invalid-del-target-join
    "del (x or [])${backslash}#bad\n42\n"
    "^>>> SyntaxError: unexpected character after line continuation character .*line 1, column 15[^\n]*\n>>> 42\n>>> \n$")
expect_repl(repl-invalid-with-target-join
    "with io.StringIO() as [1]${backslash}#bad\n42\n"
    "^>>> SyntaxError: unexpected character after line continuation character .*line 1, column 27[^\n]*\n>>> 42\n>>> \n$")
expect_repl(repl-line-continuation-in-suite
    "if True:\n    x = 1 + ${backslash}\n2\n\nx\n"
    "^>>> ${continuation_prompt}${continuation_prompt}${continuation_prompt}>>> 3\n>>> \n$")
expect_repl(repl-invalid-line-continuation
    "x = 1 + ${backslash} # comment\n42\n"
    "^>>> SyntaxError: unexpected character after line continuation character [^\n]*\n>>> 42\n>>> \n$")
expect_repl(repl-line-continuation-stdin-eof
    "x = 1 + ${backslash}\n"
    "^>>> ${continuation_prompt}\n$")

expect_repl(repl-flush-before-prompt [=[
print('partial', end='')
42
]=] "^>>> partial>>> 42\n>>> \n$")

expect_repl(repl-flush-before-result [=[
class Item:
    def __repr__(self):
        print('from repr ', end='')
        return 'item'

Item()
]=] ">>> from repr item\n>>> \n$")

expect_repl(repl-flush-before-error [=[
import sys
class BrokenOutput:
    def flush(self):
        raise RuntimeError('flush failed')

class Message:
    def __str__(self):
        sys.stderr.write('from str ')
        return 'original error'

sys.stderr = sys.stdout; sys.stdout = BrokenOutput(); raise ValueError(Message())
42
]=] ">>> from str ValueError: original error\n>>> 42\n>>> \n$")

expect_repl(repl-flush-bytecode [=[
print('python output', flush=True)
]=] "^>>> Code object:.*\npython output\n>>> \n$" --print-bytecode)

expect_repl(repl-flush-current-streams [=[
import sys; from io import StringIO
_ = sys.stdout.write('retained'); sys.stdout = StringIO()
sys.stdout = sys.__stdout__; print('current', end='')
]=] "^>>> >>> >>> retainedcurrent>>> \n$")
