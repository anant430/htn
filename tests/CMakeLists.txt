# One munit binary per unit, registered with ctest. Keeping the suites
# separate means a crash in one (they run real sockets and real threads)
# still reports the others.

# munit is vendored and has warnings we do not intend to fight.
add_library(munit STATIC vendor/munit.c)
target_include_directories(munit PUBLIC vendor)
target_compile_options(munit PRIVATE -w)

function(htn_test name)
    add_executable(${name} ${name}.c)
    target_link_libraries(${name} PRIVATE htn_lib munit)
    target_compile_options(${name} PRIVATE -Wno-conversion -Wno-shadow -Wno-format)
    add_test(NAME ${name} COMMAND ${name} --no-fork)
    set_tests_properties(${name} PROPERTIES TIMEOUT 120)
endfunction()

htn_test(test_net)
htn_test(test_conn)
htn_test(test_pool)
htn_test(test_events)
htn_test(test_framer)
htn_test(test_proto)
htn_test(test_spsc)
htn_test(test_hdr)
htn_test(test_logring)
htn_test(test_admin)
htn_test(test_server)
