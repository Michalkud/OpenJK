# Recast & Detour (navigation meshes), bundled unchanged from
#   https://github.com/recastnavigation/recastnavigation  tag v1.6.0 (6dc1667f580357e8a2154c28b7867bea7e8ad3a7)
# Only Recast/ and Detour/ (Include + Source, without RecastLayers.cpp: no tile cache), zlib licence (License.txt).
#
# A static relocatable library for the JK2 game DLL (the coop guide line, code/coop/coop_navmesh.*) and the coop
# unit tests. Consumers link the target `recastnav`, which brings its include directories and DT_POLYREF64.

set(RecastNavFiles
	Recast/Source/Recast.cpp
	Recast/Source/RecastAlloc.cpp
	Recast/Source/RecastArea.cpp
	Recast/Source/RecastAssert.cpp
	Recast/Source/RecastContour.cpp
	Recast/Source/RecastFilter.cpp
	Recast/Source/RecastMesh.cpp
	Recast/Source/RecastMeshDetail.cpp
	Recast/Source/RecastRasterization.cpp
	Recast/Source/RecastRegion.cpp
	Detour/Source/DetourAlloc.cpp
	Detour/Source/DetourAssert.cpp
	Detour/Source/DetourCommon.cpp
	Detour/Source/DetourNavMesh.cpp
	Detour/Source/DetourNavMeshBuilder.cpp
	Detour/Source/DetourNavMeshQuery.cpp
	Detour/Source/DetourNode.cpp
	)

add_library(recastnav STATIC ${RecastNavFiles})
set_target_properties(recastnav PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(recastnav PUBLIC
	"${CMAKE_CURRENT_SOURCE_DIR}/Recast/Include"
	"${CMAKE_CURRENT_SOURCE_DIR}/Detour/Include")
# 64-bit polygon references: a big level in small tiles needs more tile and polygon bits than 32 leave
target_compile_definitions(recastnav PUBLIC DT_POLYREF64=1)
if(MSVC)
	target_compile_options(recastnav PRIVATE /W3)
else()
	target_compile_options(recastnav PRIVATE -w)
endif()
# (hidden like the game DLL's own symbols: nothing of it is exported)
if(OPENJK_VISIBILITY_FLAGS)
	target_compile_options(recastnav PRIVATE ${OPENJK_VISIBILITY_FLAGS})
endif()
