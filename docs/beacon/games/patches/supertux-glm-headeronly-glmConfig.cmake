# Beacon games: glm as header-only (the HaikuPorts glm package also builds a
# libglm.so, which SuperTux does not need).
if(NOT TARGET glm::glm)
  add_library(glm::glm INTERFACE IMPORTED)
  set_target_properties(glm::glm PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_SYSROOT}/boot/system/develop/headers")
endif()
set(glm_FOUND TRUE)
