// stb_image (public domain / MIT, v2.30), JPEG only: decodes NACP icons (icon.jpg).
// Built without -Werror (third-party code).
#define STB_IMAGE_IMPLEMENTATION
#include "stb_cfg.h"
// stb_image_write (public domain, v1.19, nothings/stb 6b5799b): the HOME icons' JPEG (titleinfo.c)
#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "vendor/stb_image_write.h"
