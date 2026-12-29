#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <string.h>

static int
test_render(void)
{
   const char *renderer = (const char *)glGetString(GL_RENDERER);
   const char *version = (const char *)glGetString(GL_VERSION);
   if (!renderer || !version)
      return 4;
   printf("GL_RENDERER=%s\nGL_VERSION=%s\n", renderer, version);
   fflush(stdout);
   if (!strstr(renderer, "Panfrost"))
      return 5;

   glViewport(0, 0, 64, 64);
   glDrawBuffer(GL_BACK);
   glReadBuffer(GL_BACK);
   glDisable(GL_DITHER);
   for (unsigned i = 0; i < 2; ++i) {
      glClearColor(0, 0, 1, 1);
      glClear(GL_COLOR_BUFFER_BIT);
      glColor3f(i ? 0 : 1, i ? 1 : 0, 0);
      glBegin(GL_TRIANGLES);
      glVertex2f(-1, -1);
      glVertex2f(1, -1);
      glVertex2f(0, 1);
      glEnd();
      glFinish();

      GLubyte center[4] = {0}, corner[4] = {0};
      glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, center);
      glReadPixels(1, 62, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, corner);
      GLenum error = glGetError();
      printf("frame %u center=%u,%u,%u corner=%u,%u,%u error=0x%x\n",
             i, center[0], center[1], center[2],
             corner[0], corner[1], corner[2], error);
      if (error != GL_NO_ERROR || center[i] < 250 || center[1-i] > 5 ||
          center[2] > 5 || corner[0] > 5 || corner[1] > 5 || corner[2] < 250)
         return 6;
   }
   return 0;
}

int
main(void)
{
   HWND window = CreateWindowA("STATIC", "Panfrost", WS_POPUP,
                               0, 0, 64, 64, NULL, NULL, NULL, NULL);
   if (!window)
      return 1;
   HDC dc = GetDC(window);
   PIXELFORMATDESCRIPTOR pfd = {
      .nSize = sizeof(pfd),
      .nVersion = 1,
      .dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
      .iPixelType = PFD_TYPE_RGBA,
      .cColorBits = 32,
   };
   int status = 2;
   int format = dc ? ChoosePixelFormat(dc, &pfd) : 0;
   if (format && SetPixelFormat(dc, format, &pfd)) {
      status = 3;
      HGLRC ctx = wglCreateContext(dc);
      if (ctx) {
         if (wglMakeCurrent(dc, ctx)) {
            status = test_render();
            wglMakeCurrent(NULL, NULL);
         }
         wglDeleteContext(ctx);
      }
   }
   if (dc)
      ReleaseDC(window, dc);
   DestroyWindow(window);
   printf("panfrost_smoke=%d\n", status);
   return status;
}
