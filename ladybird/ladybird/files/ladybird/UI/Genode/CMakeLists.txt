#
# The browser on Genode: one component, its user interface written with LVGL
#
# The helper services run as threads of this component (see
# Libraries/LibCore/ProcessGenode.h): the main.cpp of each service is compiled
# into it, with its ladybird_main renamed, and registered under the name of the
# service's executable. The component itself runs the Hub, which hosts the
# browser's web views.
#

add_executable(ladybird main.cpp Component.cpp BrowserWindow.cpp GenodeWebView.cpp PlayOutput.cpp)

set(genode_services WebContent RequestServer ImageDecoder Compositor Hub MediaServer AudioServer)
foreach (service IN LISTS genode_services)
    add_library(genode_main_${service} OBJECT ${LADYBIRD_SOURCE_DIR}/Services/${service}/main.cpp)
    target_compile_definitions(genode_main_${service} PRIVATE ladybird_main=ladybird_main_${service})
    get_target_property(service_libraries ${service} LINK_LIBRARIES)
    target_link_libraries(genode_main_${service} PRIVATE ${service_libraries})
    get_target_property(service_include_directories ${service} INCLUDE_DIRECTORIES)
    if (service_include_directories)
        target_include_directories(genode_main_${service} PRIVATE ${service_include_directories})
    endif()
    target_link_libraries(ladybird PRIVATE genode_main_${service} ${service_libraries})
endforeach()

# what the services' executables add to their main.cpp
target_sources(ladybird PRIVATE
    ${LADYBIRD_SOURCE_DIR}/Services/RendererSandboxUnimplemented.cpp
    ${LADYBIRD_SOURCE_DIR}/Services/Compositor/SandboxUnimplemented.cpp
    ${LADYBIRD_SOURCE_DIR}/Services/ImageDecoder/SandboxUnimplemented.cpp
    ${LADYBIRD_SOURCE_DIR}/Services/MediaServer/SandboxUnimplemented.cpp
    ${LADYBIRD_SOURCE_DIR}/Services/AudioServer/SandboxUnimplemented.cpp
)
target_include_directories(ladybird PRIVATE ${LADYBIRD_SOURCE_DIR}/Services)
