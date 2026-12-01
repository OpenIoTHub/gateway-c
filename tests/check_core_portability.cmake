# 检查可移植核心的设计约束：src/core/ 与 include/oih/ 只允许包含 C99 标准库头文件、
# 本工程的头文件与 vendored 的第三方头文件，不得直接包含任何操作系统头文件。
#
#   cmake -DCORE_DIR=... -DINCLUDE_DIR=... -P check_core_portability.cmake

set(ALLOWED_SYSTEM_HEADERS
    assert.h ctype.h errno.h float.h inttypes.h limits.h math.h stdarg.h stdbool.h
    stddef.h stdint.h stdio.h stdlib.h string.h time.h)

set(ALLOWED_LOCAL_PREFIXES "oih/" "oih_" "cJSON.h" "ikcp.h" "qrcodegen.h")

file(GLOB SOURCES "${CORE_DIR}/*.c" "${CORE_DIR}/*.h" "${INCLUDE_DIR}/*.h")
set(VIOLATIONS "")
set(CHECKED 0)

foreach(SRC ${SOURCES})
    file(STRINGS "${SRC}" LINES REGEX "^[ \t]*#[ \t]*include")
    math(EXPR CHECKED "${CHECKED} + 1")
    foreach(LINE ${LINES})
        if(LINE MATCHES "#[ \t]*include[ \t]*<([^>]+)>")
            set(HDR "${CMAKE_MATCH_1}")
            list(FIND ALLOWED_SYSTEM_HEADERS "${HDR}" IDX)
            if(IDX EQUAL -1)
                list(APPEND VIOLATIONS "${SRC}: <${HDR}>")
            endif()
        elseif(LINE MATCHES "#[ \t]*include[ \t]*\"([^\"]+)\"")
            set(HDR "${CMAKE_MATCH_1}")
            set(OK FALSE)
            foreach(PREFIX ${ALLOWED_LOCAL_PREFIXES})
                string(FIND "${HDR}" "${PREFIX}" POS)
                if(POS EQUAL 0)
                    set(OK TRUE)
                endif()
            endforeach()
            if(NOT OK)
                list(APPEND VIOLATIONS "${SRC}: \"${HDR}\"")
            endif()
        endif()
    endforeach()
endforeach()

if(CHECKED EQUAL 0)
    message(FATAL_ERROR "no source files found under ${CORE_DIR}")
endif()
if(VIOLATIONS)
    string(REPLACE ";" "\n  " TEXT "${VIOLATIONS}")
    message(FATAL_ERROR "non-portable includes in the core:\n  ${TEXT}")
endif()
message(STATUS "core portability check passed (${CHECKED} files)")
