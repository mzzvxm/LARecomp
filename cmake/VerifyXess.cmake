cmake_minimum_required(VERSION 3.25)

include("${CMAKE_CURRENT_LIST_DIR}/ReadDeps.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/ReadXess.cmake")
larecomp_read_kit(xess kit)
larecomp_read_xess("${kit}" pins)
larecomp_verify_xess_members("${kit_dir}" "${pins}" ${pins_paths})
