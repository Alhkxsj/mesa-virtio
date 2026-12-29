shared_library(
  'vkbase_d3d11', 'screen.c',
  vs_module_defs : 'vkbase.def',
  include_directories : [
    inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_gallium_drivers,
  ],
  link_whole : libd3d10umd,
  link_with : [libgallium, libgalliumvl_stub],
  dependencies : [dep_ws2_32, idep_nir, idep_mesautil, idep_xmlconfig, driver_panfrost],
  name_prefix : '',
  install : true,
)
