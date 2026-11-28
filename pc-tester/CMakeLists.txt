cmake_minimum_required(VERSION 3.28...3.30)

find_package(Qt6 REQUIRED Widgets)

add_library(pc-tester MODULE)
add_library(OBS::pc-tester ALIAS pc-tester)

target_sources(pc-tester PRIVATE pc-tester.cpp)

# No QCefWidget, no Q_OBJECT in pc-tester.cpp (button connects use
# lambdas) - so AUTOMOC is NOT needed here, unlike stream-shower.
# Do not add OBS::browser-panels: this plugin never shows a browser.
target_link_libraries(
  pc-tester
  PRIVATE
    OBS::frontend-api
    OBS::libobs
    Qt::Widgets
)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in pc-tester.rc)
  target_sources(pc-tester PRIVATE pc-tester.rc)
endif()

set_target_properties_obs(pc-tester PROPERTIES FOLDER plugins PREFIX "")
