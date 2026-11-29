cmake_minimum_required(VERSION 3.25)
project(artaxerces-installed-consumer LANGUAGES CXX)
enable_testing()
find_package(artaxerces CONFIG REQUIRED)
add_executable(installed-consumer main.cpp)
target_link_libraries(installed-consumer PRIVATE artaxerces::artaxerces)
if(WIN32)
  # The import library is harmless for static builds; shared builds need the DLL.
  add_custom_command(TARGET installed-consumer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
      $<TARGET_FILE:artaxerces::artaxerces> $<TARGET_FILE_DIR:installed-consumer>)
endif()
add_test(NAME consumer COMMAND installed-consumer)
