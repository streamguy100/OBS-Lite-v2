cmake_minimum_required(VERSION 3.28...3.30)

find_package(Qt6 REQUIRED Widgets)

add_library(tech-watcher MODULE)
add_library(OBS::tech-watcher ALIAS tech-watcher)

target_sources(tech-watcher PRIVATE tech-watcher.cpp)

# No QCefWidget, no Q_OBJECT in tech-watcher.cpp (button connects use
# lambdas) - so AUTOMOC is NOT needed here, unlike stream-shower.
# Do not add OBS::browser-panels: this plugin never shows a browser.
target_link_libraries(
  tech-watcher
  PRIVATE
    OBS::frontend-api
    OBS::libobs
    Qt::Widgets
)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in tech-watcher.rc)
  target_sources(tech-watcher PRIVATE tech-watcher.rc)
endif()

set_target_properties_obs(tech-watcher PROPERTIES FOLDER plugins PREFIX "")
