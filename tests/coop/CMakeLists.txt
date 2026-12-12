# tests/coop/CMakeLists.txt
set(CoopDir "${CMAKE_SOURCE_DIR}/code/coop")
set(CoopTestFiles main.cpp test_sanity.cpp test_adr.cpp test_reliable.cpp test_netsim.cpp test_entnum.cpp test_owner.cpp test_delta.cpp
	test_snap.cpp test_csrep.cpp test_door.cpp test_move.cpp test_revive.cpp test_script.cpp test_skip.cpp test_standin.cpp test_leave.cpp test_portal.cpp test_mover.cpp test_bug.cpp test_puppet.cpp test_path.cpp test_deathcam.cpp test_version.cpp test_seal.cpp
	${CoopDir}/coop_door.cpp ${CoopDir}/coop_move.cpp ${CoopDir}/coop_adr.cpp ${CoopDir}/coop_reliable.cpp ${CoopDir}/coop_netsim.cpp ${CoopDir}/coop_entnum.cpp ${CoopDir}/coop_owner.cpp
	${CoopDir}/coop_delta.cpp ${CoopDir}/coop_snap.cpp ${CoopDir}/coop_csrep.cpp ${CoopDir}/coop_revive.cpp ${CoopDir}/coop_script.cpp ${CoopDir}/coop_skip.cpp ${CoopDir}/coop_standin.cpp ${CoopDir}/coop_leave.cpp ${CoopDir}/coop_portal.cpp ${CoopDir}/coop_mover.cpp ${CoopDir}/coop_bug.cpp ${CoopDir}/coop_puppet.cpp ${CoopDir}/coop_path.cpp ${CoopDir}/coop_deathcam.cpp ${CoopDir}/coop_version.cpp ${CoopDir}/coop_seal.cpp)
add_executable(CoopTests ${CoopTestFiles})
target_include_directories(CoopTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CoopDir})
add_test(NAME coop COMMAND CoopTests)
