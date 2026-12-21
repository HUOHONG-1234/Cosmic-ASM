if(NOT WIN32)
  return()
endif()

# 构建期把工具链二进制内嵌成 C 数组（payload.inc）。
# embed_tool 目标在顶层 native/CMakeLists.txt 里定义（cosmicrt 镜像也用它内嵌）。

set(INSTALLER_BUILD_DIR ${CMAKE_CURRENT_BINARY_DIR})
set(INSTALLER_PAYLOAD_INC ${INSTALLER_BUILD_DIR}/payload.inc)
set(INSTALLER_LICENSE ${CMAKE_SOURCE_DIR}/../LICENSE)

add_custom_command(
  OUTPUT ${INSTALLER_PAYLOAD_INC}
  COMMAND embed_tool ${INSTALLER_PAYLOAD_INC}
    cosmic=$<TARGET_FILE:cosmic>
    cosmicc=$<TARGET_FILE:cosmicc>
    cosmicvm=$<TARGET_FILE:cosmicvm>
    cosp=$<TARGET_FILE:cosp>
    libcosmic_core=$<TARGET_FILE:cosmic_core>
    license=${INSTALLER_LICENSE}
  DEPENDS embed_tool
    $<TARGET_FILE:cosmic>
    $<TARGET_FILE:cosmicc>
    $<TARGET_FILE:cosmicvm>
    $<TARGET_FILE:cosp>
    $<TARGET_FILE:cosmic_core>
    ${INSTALLER_LICENSE}
  COMMENT "Embedding the Cosmic ASM toolchain into payload.inc"
  VERBATIM)

add_executable(cosmic-setup cosmic_setup.c ${INSTALLER_PAYLOAD_INC} ${CMAKE_SOURCE_DIR}/common/buf.c)
target_include_directories(cosmic-setup PRIVATE ${CMAKE_SOURCE_DIR}/common ${INSTALLER_BUILD_DIR})
target_link_libraries(cosmic-setup PRIVATE shell32 ole32 uuid advapi32 user32)
set_source_files_properties(${INSTALLER_PAYLOAD_INC} PROPERTIES GENERATED TRUE)

if(MSVC)
  target_compile_options(cosmic-setup PRIVATE /W3)
endif()

add_test(
  NAME installer_roundtrip
  COMMAND ${CMAKE_COMMAND}
    -DSETUP=$<TARGET_FILE:cosmic-setup>
    -DCOSMIC=$<TARGET_FILE:cosmic>
    -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}/_installer_test
    -P ${CMAKE_CURRENT_SOURCE_DIR}/roundtrip.cmake)

