# SPDX-License-Identifier: GPL-3.0-or-later WITH GPL-3.0-linking-exception
#
# Zephyr includes this file early (module_ext_root in zephyr/module.yml), before
# the devicetree stage, because keymap overlays include the generated tokens.

get_filename_component(remappr_root ${CMAKE_CURRENT_LIST_DIR}/.. REALPATH)
set(remappr_behaviors ${remappr_root}/behaviors)
set(remappr_behavior_gen ${remappr_root}/tools/behaviors/gen_behaviors.py)
set(remappr_behavior_out ${CMAKE_BINARY_DIR}/remappr_behaviors)

file(GLOB remappr_behavior_manifests CONFIGURE_DEPENDS ${remappr_behaviors}/*/behavior.yaml)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${remappr_behavior_manifests} ${remappr_behaviors}/ids.lock ${remappr_behavior_gen})

execute_process(
  COMMAND ${PYTHON_EXECUTABLE} ${remappr_behavior_gen}
          --behaviors ${remappr_behaviors} --out ${remappr_behavior_out}
  RESULT_VARIABLE remappr_behavior_result
  ERROR_VARIABLE remappr_behavior_error
)
if(NOT remappr_behavior_result EQUAL 0)
  message(FATAL_ERROR "${remappr_behavior_error}")
endif()

list(APPEND DTS_ROOT ${remappr_behavior_out})
