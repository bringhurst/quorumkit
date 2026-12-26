# Check the program a reader copies and the answer they expect to see.
file(READ "${PAGE}" guide)
file(READ "${SOURCE}" code)
get_filename_component(extension "${SOURCE}" LAST_EXT)
string(SUBSTRING "${extension}" 1 -1 language)

string(FIND "${guide}" "```${language}\n${code}```" example)
if(example EQUAL -1)
  message(FATAL_ERROR "${PAGE} does not show ${SOURCE}")
endif()

execute_process(COMMAND "${PROGRAM}" OUTPUT_VARIABLE output COMMAND_ERROR_IS_FATAL ANY)
string(FIND "${guide}" "```text\n${output}```" answer)
if(answer EQUAL -1)
  message(FATAL_ERROR "${PAGE} does not show this output:\n${output}")
endif()
