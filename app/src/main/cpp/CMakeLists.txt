cmake_minimum_required(VERSION 3.22)
project(merge CXX)
add_library(merge SHARED merge.cpp jni.cpp ai_jni.cpp)   # ai_jni.cpp: AI normals
target_compile_features(merge PRIVATE cxx_std_17)
target_compile_options(merge PRIVATE -O3 -ffast-math -Wall)
target_link_options(merge PRIVATE -Wl,-z,max-page-size=16384)
target_link_libraries(merge jnigraphics)
