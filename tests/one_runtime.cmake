# tests/one_runtime.cmake — programs, sockets and waits: jaal's, through mayag.
#
#   cmake -DROOT=<repo> -DALLOW=<repo>/tests/allow_runtime.txt -P tests/one_runtime.cmake
#
# jaal has the one fork, the one reaper, the one wait and the one local socket
# of the stack, each held to one suite on every OS. hand reaches them by
# mayag's name (<mayag/core/os.hpp>) and calls none of the OS's own:
#
#   need                          say it with
#   ────────────────────────────  ──────────────────────────────────────────────
#   run a program, talk to one    hand::proc::run / Channel (mayag::os::Process)
#   a program that is nobody's    hand::spawn_detached (mayag::os::start_detached)
#   wait on handles               mayag::os::Reactor
#
# A line that calls the OS for one of these is an error unless
# tests/allow_runtime.txt grants that file an exact COUNT of them, with the
# reason. A new one fails; so does a grant no longer used up: it only shrinks.

include(${CMAKE_CURRENT_LIST_DIR}/../external/mayag/tests/lint/lines.cmake)
lint_lines(${ALLOW} allow_lines)
set(granted "")
foreach(l IN LISTS allow_lines)
    string(REGEX REPLACE "#.*" "" l "${l}")
    string(STRIP "${l}" l)
    if(l STREQUAL "")
        continue()
    endif()
    string(REGEX MATCH "^([^:]+): *([0-9]+)$" m "${l}")
    if(NOT m)
        message(FATAL_ERROR "one_runtime: bad grant line: ${l}")
    endif()
    set(grant_${CMAKE_MATCH_1} ${CMAKE_MATCH_2})
    list(APPEND granted ${CMAKE_MATCH_1})
endforeach()

# Names nothing else has: with or without the `::`.
set(plain "fork|vfork|forkpty|openpty|posix_spawnp?|execvp?e?|execl[ep]?|waitpid|waitid|wait[34]|ppoll|pselect|epoll_[a-z0-9_]+|kqueue|kevent|eventfd|pipe2|socketpair|accept4|sendmsg|recvmsg|sigaction|CreateProcess[AW]|CreatePipe|CreateNamedPipe[AW]|ConnectNamedPipe|CreatePseudoConsole|TerminateProcess|CreateEvent[AW]|WaitForSingleObject(Ex)?|WaitForMultipleObjects(Ex)?")
# Names of hand's own functions too: the OS's when called from the global scope.
set(global "poll|select|pipe|socket|bind|listen|accept|connect|flock|kill|killpg|signal")
set(call "(^|[^A-Za-z0-9_>.:])((::)?(${plain})|::(${global}))\\(")

file(GLOB_RECURSE files RELATIVE ${ROOT} ${ROOT}/src/*.cpp ${ROOT}/src/*.hpp ${ROOT}/include/hand/*.hpp)
set(bad 0)
set(left 0)
foreach(rel ${files})
    lint_lines(${ROOT}/${rel} lines)
    set(n 0)
    set(hits "")
    foreach(l IN LISTS lines)
        lint_unescape(l)
        string(REGEX REPLACE "//.*" "" code "${l}")
        if(code MATCHES "${call}")
            math(EXPR n "${n}+1")
            string(APPEND hits "\n    ${l}")
        endif()
    endforeach()
    set(allowed 0)
    if(DEFINED grant_${rel})
        set(allowed ${grant_${rel}})
    endif()
    math(EXPR left "${left}+${n}")
    if(n GREATER allowed)
        message(SEND_ERROR "one_runtime: ${rel} calls the OS on ${n} line(s), ${allowed} granted. "
                "Use mayag::os (<mayag/core/os.hpp>) or hand::proc:${hits}")
        math(EXPR bad "${bad}+1")
    elseif(n LESS allowed)
        message(SEND_ERROR "one_runtime: ${rel} is granted ${allowed} but uses ${n}: tighten tests/allow_runtime.txt")
        math(EXPR bad "${bad}+1")
    endif()
endforeach()
foreach(g ${granted})
    if(NOT EXISTS ${ROOT}/${g})
        message(SEND_ERROR "one_runtime: a grant for ${g}, which does not exist")
        math(EXPR bad "${bad}+1")
    endif()
endforeach()
if(bad GREATER 0)
    message(FATAL_ERROR "one_runtime: ${bad} violation(s)")
endif()
message(STATUS "one_runtime: ${left} line(s) still call the OS's runtime directly, all granted")
