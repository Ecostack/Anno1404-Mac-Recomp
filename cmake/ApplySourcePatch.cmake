# Apply a tracked patch to a hash-pinned ExternalProject source, idempotently.
find_program(patch_git git REQUIRED)
# Inside a git work tree, git apply skips what lies outside the current folder
# and still succeeds, which a build under a game in this repository would be.
get_filename_component(source_parent "${SOURCE_DIR}" DIRECTORY)
set(ENV{GIT_CEILING_DIRECTORIES} "${source_parent}")
execute_process(COMMAND "${patch_git}" apply --reverse --check "${PATCH_FILE}"
  WORKING_DIRECTORY "${SOURCE_DIR}" RESULT_VARIABLE already_applied OUTPUT_QUIET ERROR_QUIET)
if(NOT already_applied EQUAL 0)
  execute_process(COMMAND "${patch_git}" apply "${PATCH_FILE}"
    WORKING_DIRECTORY "${SOURCE_DIR}" RESULT_VARIABLE apply_failed)
  execute_process(COMMAND "${patch_git}" apply --reverse --check "${PATCH_FILE}"
    WORKING_DIRECTORY "${SOURCE_DIR}" RESULT_VARIABLE applied OUTPUT_QUIET ERROR_QUIET)
  if(apply_failed OR NOT applied EQUAL 0)
    message(FATAL_ERROR "Pinned source does not take ${PATCH_FILE}")
  endif()
endif()
