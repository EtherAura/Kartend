target_sources(kartend_ui PRIVATE
  bindingvisualizerdialog.cpp
  commandpalettedialog.cpp
  errordialog.cpp
  firstrunwizard.cpp
  libraryonboardingwizard.cpp
  searchpresetsdialog.cpp
  shortcutsdialog.cpp
  statisticsdialog.cpp
  updatedialog.cpp
  bindingvisualizerdialog.h
  commandpalettedialog.h
  errordialog.h
  firstrunwizard.h
  libraryonboardingwizard.h
  searchpresetsdialog.h
  shortcutsdialog.h
  statisticsdialog.h
  updatedialog.h
)

add_subdirectory(settings)
add_subdirectory(collection)
add_subdirectory(item)
add_subdirectory(launcher)
add_subdirectory(scraper)
add_subdirectory(kart)
add_subdirectory(dataudit)
