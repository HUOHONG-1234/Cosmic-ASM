# cosmic-setup 往返测试：静默安装到临时目录 → 校验文件与版本 → 静默卸载 → 校验清理干净。
if(NOT SETUP OR NOT COSMIC)
  message(FATAL_ERROR "SETUP and COSMIC are required")
endif()

file(REMOVE_RECURSE "${WORKDIR}")

execute_process(
  COMMAND "${SETUP}" /S /ACCEPT-LICENSE /NOPATH /NOSHORTCUT "/D=${WORKDIR}"
  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "install failed (${rc}): ${out}\n${err}")
endif()

foreach(file cosmic.exe cosmicc.exe cosmicvm.exe cosp.exe libcosmic_core.dll LICENSE.txt)
  if(NOT EXISTS "${WORKDIR}/${file}")
    message(FATAL_ERROR "missing installed file: ${file}")
  endif()
endforeach()

execute_process(
  COMMAND "${WORKDIR}/cosmic.exe" version
  RESULT_VARIABLE rc OUTPUT_VARIABLE version_out ERROR_VARIABLE version_err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "installed cosmic.exe failed: ${version_err}")
endif()
if(NOT version_out MATCHES "cosmic [0-9]+\\.[0-9]+\\.[0-9]+")
  message(FATAL_ERROR "unexpected version output: ${version_out}")
endif()

execute_process(
  COMMAND "${SETUP}" /S /UNINSTALL "/D=${WORKDIR}"
  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "uninstall failed (${rc}): ${out}\n${err}")
endif()
if(EXISTS "${WORKDIR}")
  file(GLOB leftover "${WORKDIR}/*")
  message(FATAL_ERROR "install folder not removed: ${leftover}")
endif()

message(STATUS "installer roundtrip ok: ${version_out}")
