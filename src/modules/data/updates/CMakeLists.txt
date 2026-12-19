target_sources(kartend_data PRIVATE
  updaterelease.cpp
  updaterelease.h
  updateservice.cpp
  updateservice.h
)

if (WIN32)
  target_link_libraries(kartend_data PUBLIC ole32 uuid)
endif()
