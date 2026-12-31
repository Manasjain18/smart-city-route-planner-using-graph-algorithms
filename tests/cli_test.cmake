# End-to-end check of the command-line tool: cmake -DCLI=... -DEXAMPLE=... -DWORK=... -P this
file(REMOVE_RECURSE ${WORK})
file(MAKE_DIRECTORY ${WORK})
set(graph ${WORK}/town.rrg)

# run(<expected exit code> <regex for stdout+stderr> <args...>)
function(run code pattern)
  execute_process(COMMAND ${CLI} ${ARGN}
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT result STREQUAL "${code}")
    message(FATAL_ERROR "${ARGN}: exit ${result}, expected ${code}\n${out}${err}")
  endif()
  if(NOT "${out}${err}" MATCHES "${pattern}")
    message(FATAL_ERROR "${ARGN}: output does not match '${pattern}'\n${out}${err}")
  endif()
endfunction()

run(0 "6 nodes, 10 arcs" import --text ${EXAMPLE} --out ${graph})

# 0 -> 2: along the top is 180 s; via 3 and 4 is 260 s.
foreach(algorithm dijkstra astar)
  run(0 "cost: +180000.*path: +0 1 2 " route --graph ${graph} --from 0 --to 2 --algorithm ${algorithm})
endforeach()

run(3 "needs landmarks" route --graph ${graph} --from 0 --to 2 --algorithm alt)
run(0 "added 3 time landmarks" landmarks --graph ${graph} --count 3)
run(0 "cost: +180000" route --graph ${graph} --from 0 --to 2 --algorithm alt)
run(0 "landmarks: +3 for time" info --graph ${graph})

# 3 -> 4 is one-way, so the way back goes round through 0 and 1.
run(0 "cost: +330000.*path: +4 1 0 3 " route --graph ${graph} --from 4 --to 3)

run(1 "no route" route --graph ${graph} --from 0 --to 5)
run(2 "outside the graph" route --graph ${graph} --from 0 --to 99)
run(2 "usage" route --graph ${graph} --from 0)
run(2 "unknown option" info --graph ${graph} --bogus 1)
run(3 "not a road graph" info --graph ${EXAMPLE})
run(3 "cannot open" info --graph ${WORK}/missing.rrg)

run(0 "400 nodes.*synthetic" generate --width 20 --height 20 --seed 7 --out ${WORK}/grid.rrg)
run(0 "SYNTHETIC" info --graph ${WORK}/grid.rrg)
