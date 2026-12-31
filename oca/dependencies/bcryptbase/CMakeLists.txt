
add_definitions(-D__WINESRC__)
include_directories(
    ${REACTOS_SOURCE_DIR}/sdk/include/reactos/wine)
spec2def(bcryptbase.dll bcryptbase.spec ADD_IMPORTLIB)

list(APPEND SOURCE
    version.rc
    ${CMAKE_CURRENT_BINARY_DIR}/bcryptbase_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/bcryptbase.def)

add_library(bcryptbase MODULE ${SOURCE})
set_module_type(bcryptbase win32dll)
target_link_libraries(bcryptbase wine)
add_importlibs(bcryptbase advapi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET bcryptbase DESTINATION reactos/system32 FOR all)
