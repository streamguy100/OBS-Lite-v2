cmake_minimum_required(VERSION 3.28...3.30)

find_package(Qt6 REQUIRED Widgets)

add_library(overlay-stuff MODULE)
add_library(OBS::overlay-stuff ALIAS overlay-stuff)

target_sources(overlay-stuff PRIVATE overlay-stuff.cpp)

target_link_libraries(
  overlay-stuff
  PRIVATE
    OBS::frontend-api
    OBS::libobs
    Qt::Widgets
)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in overlay-stuff.rc)
  target_sources(overlay-stuff PRIVATE overlay-stuff.rc)
endif()

# AUTOMOC is NOT needed here (unlike stream-shower): this plugin uses
# no QCefWidget and declares no Q_OBJECT class. All button connects
# use lambdas; Qt's own moc covers QPushButton / QSpinBox / QLabel.
# Do NOT add AUTOMOC "just in case" - it is not required for this file.
set_target_properties_obs(overlay-stuff PROPERTIES FOLDER plugins PREFIX "")
