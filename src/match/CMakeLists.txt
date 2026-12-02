add_library(${MATCH_LIB_NAME}
    match.cpp
)
target_include_directories(${MATCH_LIB_NAME} PUBLIC
    ${PROJECT_SOURCE_DIR}/include
)
target_link_libraries(${MATCH_LIB_NAME}
    PUBLIC ${PHYSICS_LIB_NAME} ${CONTROLLER_BASE_LIB_NAME}
    PRIVATE pika_warnings
)
target_compile_features(${MATCH_LIB_NAME} PRIVATE cxx_std_23)
