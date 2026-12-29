#include "pipe/p_screen.h"
#include "panfrost/pan_public.h"
#include "util/driconf.h"

struct pipe_screen *d3d10_create_screen(void);

struct pipe_screen *
d3d10_create_screen(void)
{
   static const driOptionDescription options[] = {
#include "panfrost/driinfo_panfrost.h"
   };
   driOptionCache info = {0}, cache = {0};
   struct pipe_screen_config config = {
      .options_info = &info,
      .options = &cache,
   };
   driParseOptionInfo(&info, options, ARRAY_SIZE(options));
   struct pipe_screen *screen = panfrost_create_screen(-1, &config, NULL);
   driDestroyOptionCache(&cache);
   driDestroyOptionInfo(&info);
   return screen;
}
