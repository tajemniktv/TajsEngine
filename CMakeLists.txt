cmake_minimum_required(VERSION 4.4)
project(TajsEngine LANGUAGES CXX)

add_executable(TajsEngine editor/main.cpp)
target_compile_features(TajsEngine PRIVATE cxx_std_23)
