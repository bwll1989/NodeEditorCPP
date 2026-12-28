# TUIO node family: entry-side only (TuioIn).
# TuioOut was removed 2026-12-28: the out direction cannot converge to a
# standard node-data contract (per-consumer field mapping grows without
# bound) and duplicates the OSC egress; In keeps the device-adapter role.
# Registered in ../CMakeLists.txt ALL_NODES as the single "TUIO" entry.
add_subdirectory(TuioInNode)
