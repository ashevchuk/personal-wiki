# Run on every build (see the wiki_version target): writes OUTPUT with
# VERSION, plus "+<commit>[-dirty]" unless this is a clean checkout of tag
# v<VERSION>. Container builds, including the release ones, have no .git
# and get the plain VERSION.
function(run_git out_var)
  execute_process(
    COMMAND git --no-optional-locks -C "${SOURCE_DIR}" ${ARGN}
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
    RESULT_VARIABLE result
    OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT result EQUAL 0)
    message(WARNING "git ${ARGN} failed (${result}): ${error}")
    set(git_failed TRUE PARENT_SCOPE)
  endif()
  set(${out_var} "${output}" PARENT_SCOPE)
endfunction()

set(WIKI_VERSION "${VERSION}")
if(EXISTS "${SOURCE_DIR}/.git")
  set(git_failed FALSE)
  run_git(commit rev-parse --short HEAD)
  run_git(release_tag tag --points-at HEAD --list "v${VERSION}")
  run_git(changes status --porcelain --untracked-files=no)
  if(git_failed)
    string(APPEND WIKI_VERSION "+unknown")
  elseif(changes)
    string(APPEND WIKI_VERSION "+${commit}-dirty")
  elseif(NOT release_tag)
    string(APPEND WIKI_VERSION "+${commit}")
  endif()
endif()

# Leaves OUTPUT untouched when its content is the same, so nothing rebuilds.
file(CONFIGURE OUTPUT "${OUTPUT}" CONTENT "#define WIKI_VERSION \"@WIKI_VERSION@\"\n" @ONLY)
