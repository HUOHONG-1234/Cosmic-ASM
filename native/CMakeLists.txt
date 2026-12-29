cmake_minimum_required(VERSION 3.16)
project(cosmic_v12 C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

if(MSVC)
  add_compile_options(/W3)
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-unused-function)
  if(WIN32)
    add_compile_options(-D__USE_MINGW_ANSI_STDIO=1)
  endif()
  if(WIN32 OR (UNIX AND NOT APPLE))
    add_compile_definitions(COSMIC_HAS_RT_BLOB)
  endif()
endif()

set(COSMIC_INCLUDES common isa front vm gui cosp arch back crypto ${CMAKE_BINARY_DIR})

file(GLOB COMMON_SOURCES common/*.c)
# v21: shared CBC1/CBC2 format support (parser, verifier, writer, converter)
list(APPEND COMMON_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/isa/cbc.c)
# v22: shared CBC2 TYPES (TYP1) analyzer / serializer / validator
list(APPEND COMMON_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/isa/typeinfo.c)
file(GLOB CRYPTO_SOURCES crypto/*.c)
file(GLOB ARCH_SOURCES arch/*.c)
file(GLOB FRONT_SOURCES front/*.c)
list(REMOVE_ITEM FRONT_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/front/cosmicc_main.c)
file(GLOB VM_SOURCES vm/*.c)
list(REMOVE_ITEM VM_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/vm/cosmicvm_main.c)
file(GLOB GUI_SOURCES gui/*.c)
file(GLOB COSP_SOURCES cosp/*.c)
list(REMOVE_ITEM COSP_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/cosp/cosp_main.c)
file(GLOB BACK_SOURCES back/*.c)

# ---------------------------------------------------------------------------
# v12 Tabby Cat: cosmicrt 运行时镜像（固定 RVA，AOT 产物内嵌它，不再需要外部工具）
# 以及构建期生成的 rt_payload.inc（镜像字节）与 rt_abi.inc（导出符号地址）。
# ---------------------------------------------------------------------------
set(RT_PAYLOAD_INC ${CMAKE_BINARY_DIR}/rt_payload.inc)
set(RT_ABI_INC ${CMAKE_BINARY_DIR}/rt_abi.inc)
if(WIN32 OR (UNIX AND NOT APPLE))
  add_executable(embed_tool ${CMAKE_CURRENT_SOURCE_DIR}/installer/embed_tool.c ${COMMON_SOURCES})
  target_include_directories(embed_tool PRIVATE common)

  if(WIN32)
    add_executable(cosmicrt
      rt/rt_exports.c rt/rt_jit_stubs.c
      vm/tls13.c vm/tls_sig.c vm/tls_x509.c vm/tls_net.c
      vm/vm.c vm/value.c vm/bigint.c vm/gc.c vm/builtins.c vm/dll.c vm/task.c vm/numloop.c vm/feedback.c vm/funcjit.c
      arch/cpu.c arch/x64.c
      ${COMMON_SOURCES} ${CRYPTO_SOURCES} ${GUI_SOURCES})
    target_link_libraries(cosmicrt PRIVATE ws2_32 crypt32)
    target_include_directories(cosmicrt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/common ${CMAKE_CURRENT_SOURCE_DIR}/isa
      ${CMAKE_CURRENT_SOURCE_DIR}/vm ${CMAKE_CURRENT_SOURCE_DIR}/gui ${CMAKE_CURRENT_SOURCE_DIR}/crypto
      ${CMAKE_CURRENT_SOURCE_DIR}/arch)
    target_compile_definitions(cosmicrt PRIVATE COSMIC_RT_BUILD)
    target_compile_options(cosmicrt PRIVATE -fno-stack-protector -fno-asynchronous-unwind-tables -fno-ident)
    target_link_options(cosmicrt PRIVATE
      -nostartfiles
      -static-libgcc
      -Wl,-S
      -Wl,--gc-sections
      -Wl,--image-base,0x140400000
      -Wl,--section-alignment,0x200000
      -Wl,-e,cosmic_rt_entry_stub
      -Wl,-Map=${CMAKE_BINARY_DIR}/cosmicrt.map)
  else()
    # Linux x86-64: cosmicrt is a complete static non-PIE executable; the AOT
    # compiler copies its PT_LOAD segments verbatim into the output ELF at the
    # same virtual addresses and points the config slot at the generated code.
    add_executable(cosmicrt
      rt/rt_exports.c rt/rt_jit_stubs.c rt/rt_elf_main.c
      vm/tls13.c vm/tls_sig.c vm/tls_x509.c vm/tls_net.c
      vm/vm.c vm/value.c vm/bigint.c vm/gc.c vm/builtins.c vm/dll.c vm/task.c vm/numloop.c vm/feedback.c vm/funcjit.c
      arch/cpu.c arch/x64.c
      ${COMMON_SOURCES} ${CRYPTO_SOURCES} ${GUI_SOURCES})
    target_include_directories(cosmicrt PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/common ${CMAKE_CURRENT_SOURCE_DIR}/isa
      ${CMAKE_CURRENT_SOURCE_DIR}/vm ${CMAKE_CURRENT_SOURCE_DIR}/gui ${CMAKE_CURRENT_SOURCE_DIR}/crypto
      ${CMAKE_CURRENT_SOURCE_DIR}/arch)
    target_compile_definitions(cosmicrt PRIVATE COSMIC_RT_BUILD COSMIC_RT_ELF)
    target_compile_options(cosmicrt PRIVATE -fno-stack-protector -fno-ident)
    target_link_libraries(cosmicrt PRIVATE m)
    target_link_options(cosmicrt PRIVATE
      -static
      -no-pie
      -Wl,-Ttext-segment=0x800000
      -Wl,--gc-sections
      -Wl,-Map=${CMAKE_BINARY_DIR}/cosmicrt.map)
  endif()

  add_custom_command(
    OUTPUT ${RT_PAYLOAD_INC}
    COMMAND embed_tool ${RT_PAYLOAD_INC} cosmicrt=$<TARGET_FILE:cosmicrt>
    DEPENDS embed_tool cosmicrt
    COMMENT "Embedding the cosmicrt runtime image"
    VERBATIM)
  add_custom_command(
    OUTPUT ${RT_ABI_INC}
    COMMAND ${CMAKE_COMMAND} -DRTMAP=${CMAKE_BINARY_DIR}/cosmicrt.map -DRTOUT=${RT_ABI_INC}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/gen_rt_abi.cmake
    DEPENDS cosmicrt
    VERBATIM)
  set_source_files_properties(back/rt_payload.c PROPERTIES OBJECT_DEPENDS ${RT_PAYLOAD_INC})
  set_source_files_properties(back/x64_codegen.c PROPERTIES OBJECT_DEPENDS ${RT_ABI_INC})
endif()

set(GUI_LINKS "")
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/gui/gui_win32.c)
  set(GUI_LINKS "")
endif()
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/gui/gui_x11.c)
  if(UNIX AND NOT APPLE)
    set(GUI_LINKS X11)
  endif()
endif()

function(cosmic_link target)
  target_include_directories(${target} PRIVATE ${COSMIC_INCLUDES})
  if(WIN32)
    target_link_libraries(${target} PRIVATE ws2_32 crypt32)
    if(NOT MSVC)
      target_link_options(${target} PRIVATE -Wl,--stack,33554432)
    endif()
  else()
    find_package(Threads REQUIRED)
    target_link_libraries(${target} PRIVATE m ${CMAKE_DL_LIBS} Threads::Threads ${GUI_LINKS})
  endif()
endfunction()

set(ALL_LIBSRC ${COMMON_SOURCES} ${CRYPTO_SOURCES} ${ARCH_SOURCES} ${FRONT_SOURCES} ${VM_SOURCES} ${GUI_SOURCES} ${COSP_SOURCES} ${BACK_SOURCES})

add_executable(cosmicc front/cosmicc_main.c ${COMMON_SOURCES} ${CRYPTO_SOURCES} ${ARCH_SOURCES} ${FRONT_SOURCES} vm/numloop.c vm/numloop_codegen.c vm/nir.c vm/pbqp.c vm/v22loop.c ${BACK_SOURCES})
cosmic_link(cosmicc)

add_executable(cosmicvm vm/cosmicvm_main.c ${ALL_LIBSRC})
cosmic_link(cosmicvm)

add_executable(cosp cosp/cosp_main.c ${COMMON_SOURCES} ${COSP_SOURCES})
cosmic_link(cosp)

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/cli/cosmic_main.c)
  add_executable(cosmic cli/cosmic_main.c ${ALL_LIBSRC})
  cosmic_link(cosmic)
endif()

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/libcosmic/libcosmic.c)
  set(COSMIC_CORE_EXTRA_SOURCES "")
  if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/libcosmic/cosmic_runtime.c)
    list(APPEND COSMIC_CORE_EXTRA_SOURCES libcosmic/cosmic_runtime.c)
  endif()
  add_library(cosmic_core SHARED libcosmic/libcosmic.c ${COSMIC_CORE_EXTRA_SOURCES} ${ALL_LIBSRC})
  cosmic_link(cosmic_core)
  target_include_directories(cosmic_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
  if(WIN32 AND NOT MSVC)
    # keep the shared library self-contained (no libgcc / winpthread DLL lookup)
    target_link_options(cosmic_core PRIVATE -static-libgcc -static)
  endif()
endif()

# ---------------------------------------------------------------------------
# v12.1: embeddable VM (VM layer only; no front-end, no AOT backend).
#   cosmic_vm         static library  (libcosmic_vm.a / libcosmic_vm.a)
#   cosmic_vm_shared  shared library  (cosmic_vm.dll / libcosmic_vm.so)
# The public header is include/cosmic/vm.h; everything else is private.
# ---------------------------------------------------------------------------
set(EMBED_SOURCES
  embed/cosmic_vm.c
  vm/vm.c vm/value.c vm/bigint.c vm/gc.c vm/builtins.c vm/dll.c vm/task.c vm/jit.c vm/numloop.c vm/numloop_codegen.c vm/nir.c vm/pbqp.c vm/feedback.c vm/v22loop.c vm/funcjit.c
  vm/tls_sig.c vm/tls_x509.c vm/tls_net.c vm/tls13.c
  arch/x64.c arch/cpu.c
  back/disasm.c
  ${COMMON_SOURCES} ${CRYPTO_SOURCES} ${GUI_SOURCES})
if(COSMIC_EMBED_NO_JIT)
  list(REMOVE_ITEM EMBED_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/vm/jit.c)
  list(APPEND EMBED_SOURCES rt/rt_jit_stubs.c)
endif()

add_library(cosmic_vm_obj OBJECT ${EMBED_SOURCES})
set_target_properties(cosmic_vm_obj PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(cosmic_vm_obj
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE ${COSMIC_INCLUDES} ${CMAKE_CURRENT_SOURCE_DIR}/vm)
target_compile_definitions(cosmic_vm_obj PRIVATE COSMIC_VM_BUILD COSMIC_VM_SHARED)

# A static archive needs an archiver; some minimal MinGW gcc installs ship
# without binutils' `ar` (only as/ld), so degrade gracefully instead of failing.
set(COSMIC_HAVE_AR TRUE)
if(NOT CMAKE_AR OR CMAKE_AR STREQUAL "CMAKE_AR-NOTFOUND")
  set(COSMIC_HAVE_AR FALSE)
endif()
if(COSMIC_HAVE_AR)
  add_library(cosmic_vm STATIC $<TARGET_OBJECTS:cosmic_vm_obj>)
  target_include_directories(cosmic_vm PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
  set_target_properties(cosmic_vm PROPERTIES OUTPUT_NAME cosmic_vm)
  if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(cosmic_vm INTERFACE m ${CMAKE_DL_LIBS} Threads::Threads)
  else()
    target_link_libraries(cosmic_vm INTERFACE ws2_32 crypt32)
  endif()
else()
  message(WARNING "no archiver (ar) found: the static cosmic_vm library is skipped "
                  "(pass -DCMAKE_AR=<path to ar> to build it); the shared library still builds")
endif()

add_library(cosmic_vm_shared SHARED $<TARGET_OBJECTS:cosmic_vm_obj>)
set_target_properties(cosmic_vm_shared PROPERTIES
  OUTPUT_NAME cosmic_vm
  VERSION 6.0.0
  SOVERSION 1
  C_VISIBILITY_PRESET hidden)
if(WIN32)
  # cosmic_vm.dll (no "lib" prefix) matches the header's own naming
  set_target_properties(cosmic_vm_shared PROPERTIES PREFIX "")
endif()
target_include_directories(cosmic_vm_shared PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(WIN32 AND NOT MSVC)
  target_link_libraries(cosmic_vm_shared PRIVATE ws2_32 crypt32)
  target_link_options(cosmic_vm_shared PRIVATE -static-libgcc -static -Wl,--stack,33554432)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(cosmic_vm_shared PRIVATE m ${CMAKE_DL_LIBS} Threads::Threads)
endif()

enable_testing()
file(GLOB TEST_SOURCES tests/test_*.c)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_embed.c
                              ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ide_abi.c
                              ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_session.c)
foreach(test_source ${TEST_SOURCES})
  get_filename_component(test_name ${test_source} NAME_WE)
  add_executable(${test_name} ${test_source} ${ALL_LIBSRC})
  cosmic_link(${test_name})
  add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

# v13: side-channel timing harness and crypto throughput benchmark (driven by
# scripts/check_sidechannel.py and scripts/bench_crypto.py).
foreach(extra_target sc_timing crypto_bench)
  if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/${extra_target}.c)
    add_executable(${extra_target} tests/${extra_target}.c ${ALL_LIBSRC})
    cosmic_link(${extra_target})
  endif()
endforeach()

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_embed.c)
  # The embed test only uses the public header + the cosmic_vm library; the
  # front-end is linked purely so the test can compile tiny sources to bytecode.

  add_executable(test_embed tests/test_embed.c ${FRONT_SOURCES})
  target_include_directories(test_embed PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include ${COSMIC_INCLUDES})
  if(COSMIC_HAVE_AR)
    target_link_libraries(test_embed PRIVATE cosmic_vm)
  else()
    # No archiver in this toolchain: link the objects straight into the test.
    target_link_libraries(test_embed PRIVATE cosmic_vm_obj)
    if(WIN32)
      target_link_libraries(test_embed PRIVATE ws2_32 crypt32)
    endif()
  endif()
  if(WIN32 AND NOT MSVC)
    target_link_options(test_embed PRIVATE -Wl,--stack,33554432)
  else()
    find_package(Threads REQUIRED)
    target_link_libraries(test_embed PRIVATE m ${CMAKE_DL_LIBS} Threads::Threads)
  endif()
  add_test(NAME test_embed COMMAND test_embed)
endif()

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ide_abi.c)
  add_executable(test_ide_abi tests/test_ide_abi.c)
  target_include_directories(test_ide_abi PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  if(TARGET cosmic_core)
    target_link_libraries(test_ide_abi PRIVATE cosmic_core)
  endif()
  add_test(NAME test_ide_abi COMMAND test_ide_abi)
endif()

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_session.c)
  add_executable(test_session tests/test_session.c)
  target_include_directories(test_session PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  if(TARGET cosmic_core)
    target_link_libraries(test_session PRIVATE cosmic_core)
  endif()
  if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(test_session PRIVATE m ${CMAKE_DL_LIBS} Threads::Threads)
  endif()
  add_test(NAME test_session COMMAND test_session)
endif()

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/embed/embed_session_demo.c AND TARGET cosmic_core)
  add_executable(embed_session_demo embed/embed_session_demo.c)
  target_include_directories(embed_session_demo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
  target_link_libraries(embed_session_demo PRIVATE cosmic_core)
endif()

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/installer/cosmic_setup.c)
  add_subdirectory(installer)
endif()

