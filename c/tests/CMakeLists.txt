include(CTest)
include(FetchContent)

FetchContent_Declare(
	catch
	GIT_REPOSITORY https://github.com/catchorg/Catch2.git
	GIT_TAG v3.8.0
)
FetchContent_MakeAvailable(catch)

add_executable(tests
	# Add test files here
	tracker.cpp
    measure/timeseries.cpp
	measure/stats/gitstats.cpp
	measure/stats/subprocess_tracking.cpp
	measure/utils/osutils.cpp
)

# file(COPY testfiles ${CMAKE_CURRENT_BINARY_DIR})

target_link_libraries(tests PRIVATE Catch2::Catch2WithMain tirex::tracker libgit2 libgit2package zip)
target_include_directories(tests PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../src)
target_compile_features(tests PRIVATE cxx_std_20)

add_test(NAME tirextrackertest COMMAND tests
	#WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}/testfiles
)

# NVMLStats tests run against a fake libnvidia-ml.so.1 that is placed first on the library search path
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
	FetchContent_GetProperties(nvml)

	add_library(fake_nvml SHARED measure/stats/fake_nvml.cpp)
	set_target_properties(fake_nvml PROPERTIES
		OUTPUT_NAME nvidia-ml
		VERSION 1
		SOVERSION 1
		LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fake_nvml
		CXX_VISIBILITY_PRESET hidden
	)
	target_include_directories(fake_nvml PRIVATE ${nvml_SOURCE_DIR}/gen/)
	target_compile_features(fake_nvml PRIVATE cxx_std_20)

	add_executable(nvml_tests measure/stats/nvmlstats.cpp)
	target_link_libraries(nvml_tests PRIVATE Catch2::Catch2WithMain tirex::tracker libgit2 libgit2package zip ${CMAKE_DL_LIBS})
	target_include_directories(nvml_tests PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../src ${nvml_SOURCE_DIR}/gen/)
	target_compile_features(nvml_tests PRIVATE cxx_std_20)
	add_dependencies(nvml_tests fake_nvml)

	add_test(NAME tirextrackernvmltest COMMAND nvml_tests)
	set_tests_properties(tirextrackernvmltest PROPERTIES
		ENVIRONMENT "LD_LIBRARY_PATH=${CMAKE_CURRENT_BINARY_DIR}/fake_nvml"
	)
endif()
