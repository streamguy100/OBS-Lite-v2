cmake_minimum_required(VERSION 3.28...3.30)

find_package(Qt6 REQUIRED Widgets)

# SRT -> RTMP converter: FFmpeg avformat speaks SRT (caller) and RTMP
# (FLV). Same version obs-ffmpeg uses in this build (6.1). If FFmpeg
# is missing the configure fails loudly here instead of silently
# building a sender that cannot convert.
find_package(FFmpeg 6.1 REQUIRED avformat avcodec avutil)

add_library(srt-sender MODULE)
add_library(OBS::srt-sender ALIAS srt-sender)

target_sources(srt-sender PRIVATE srt-sender.cpp)

# No QCefWidget, no Q_OBJECT in srt-sender.cpp (button connects use
# lambdas) - so AUTOMOC is NOT needed here, unlike stream-shower.
# Do not add OBS::browser-panels: this plugin never shows a browser.
target_link_libraries(
  srt-sender
  PRIVATE
    OBS::frontend-api
    OBS::libobs
    Qt::Widgets
    FFmpeg::avformat
    FFmpeg::avcodec
    FFmpeg::avutil
)

if(OS_WINDOWS)
  configure_file(cmake/windows/obs-module.rc.in srt-sender.rc)
  target_sources(srt-sender PRIVATE srt-sender.rc)
endif()

set_target_properties_obs(srt-sender PROPERTIES FOLDER plugins PREFIX "")
