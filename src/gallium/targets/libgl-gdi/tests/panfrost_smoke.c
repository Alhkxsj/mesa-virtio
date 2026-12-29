#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <string.h>

static const PIXELFORMATDESCRIPTOR pfd = {
   .nSize = sizeof(pfd),
   .nVersion = 1,
   .dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
   .iPixelType = PFD_TYPE_RGBA,
   .cColorBits = 32,
};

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

static const char *
pump_messages(void)
{
   MSG msg;
   while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT || msg.message == WM_CLOSE)
         return "window_closed";
      TranslateMessage(&msg);
      DispatchMessageA(&msg);
   }
   return NULL;
}

static const char *
render_window(HWND window, HDC dc, DWORD style, unsigned *frame, unsigned *pixel)
{
   glDrawBuffer(GL_BACK);
   glReadBuffer(GL_BACK);
   glDisable(GL_DITHER);
   if (glGetError() != GL_NO_ERROR)
      return "back_buffer";

   for (*frame = 0; *frame < 6; ++*frame) {
      const char *pump_err = pump_messages();
      if (pump_err)
         return pump_err;

      if (*frame == 3) {
         RECT target = {0, 0, 480, 360};
         if (!AdjustWindowRect(&target, style, FALSE))
            return "AdjustWindowRect_resize";
         int resized_w = target.right - target.left;
         int resized_h = target.bottom - target.top;
         if (!SetWindowPos(window, NULL, 0, 0, resized_w, resized_h,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE))
            return "SetWindowPos";
         pump_err = pump_messages();
         if (pump_err)
            return pump_err;
         RECT resized_rect;
         if (!GetClientRect(window, &resized_rect) ||
             resized_rect.right != 480 || resized_rect.bottom != 360)
            return "resize_client_rect";
      }

      RECT rect;
      if (!IsWindowVisible(window) || IsIconic(window))
         return "window_hidden";
      if (!GetClientRect(window, &rect) || rect.right <= 0 || rect.bottom <= 0)
         return "GetClientRect";
      glViewport(0, 0, rect.right, rect.bottom);
      glClearColor(0, 0, 1, 1);
      glClear(GL_COLOR_BUFFER_BIT);
      if (glGetError() != GL_NO_ERROR)
         return "glClear";

      glColor3f(0, 1, 0);
      glBegin(GL_TRIANGLES);
      glVertex2f(-1, -1);
      glVertex2f(1, -1);
      glVertex2f(0, 1);
      glEnd();
      if (glGetError() != GL_NO_ERROR)
         return "draw_triangle";

      if (*frame == 0 || *frame == 5) {
         GLubyte rgba[4] = {0};
         glReadPixels(rect.right / 2, rect.bottom / 2, 1, 1,
                      GL_RGBA, GL_UNSIGNED_BYTE, rgba);
         if (glGetError() != GL_NO_ERROR)
            return "glReadPixels";
         *pixel = ((unsigned)rgba[0] << 16) | ((unsigned)rgba[1] << 8) | rgba[2];
         if (*pixel != 0x00ff00)
            return "center_pixel";
      }
      if (!SwapBuffers(dc))
         return "SwapBuffers";
   }
   return NULL;
}

static int
test_window(void)
{
   const char *name = "panfrost_wgl_window_test";
   WNDCLASSA wc = {
      .style = CS_OWNDC,
      .lpfnWndProc = DefWindowProcA,
      .hInstance = GetModuleHandleA(NULL),
      .lpszClassName = name,
   };
   const DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
   RECT rect = {0, 0, 320, 240};
   HWND window = NULL;
   HDC dc = NULL;
   HGLRC ctx = NULL;
   unsigned frame = 0, pixel = 0;
   char renderer[256] = "";
   const char *failure = "RegisterClass";
   ATOM atom = RegisterClassA(&wc);
   if (!atom)
      goto out;
   failure = "AdjustWindowRect";
   if (!AdjustWindowRect(&rect, style, FALSE))
      goto out;
   failure = "CreateWindow";
   window = CreateWindowA(name, name, style, CW_USEDEFAULT, CW_USEDEFAULT,
                          rect.right - rect.left, rect.bottom - rect.top,
                          NULL, NULL, wc.hInstance, NULL);
   if (!window)
      goto out;
   failure = "GetDC";
   dc = GetDC(window);
   if (!dc)
      goto out;
   failure = "ChoosePixelFormat";
   int format = ChoosePixelFormat(dc, &pfd);
   if (!format)
      goto out;
   PIXELFORMATDESCRIPTOR actual = {0};
   failure = "DescribePixelFormat";
   if (!DescribePixelFormat(dc, format, sizeof(actual), &actual) ||
       (actual.dwFlags & pfd.dwFlags) != pfd.dwFlags ||
       actual.iPixelType != PFD_TYPE_RGBA)
      goto out;
   failure = "SetPixelFormat";
   if (!SetPixelFormat(dc, format, &actual))
      goto out;
   failure = "wglCreateContext";
   ctx = wglCreateContext(dc);
   if (!ctx)
      goto out;
   failure = "wglMakeCurrent";
   if (!wglMakeCurrent(dc, ctx))
      goto out;

   const char *gl_renderer = (const char *)glGetString(GL_RENDERER);
   if (gl_renderer)
      snprintf(renderer, sizeof(renderer), "%s", gl_renderer);
   if (!gl_renderer)
      failure = "glGetString";
   else if (!strstr(renderer, "Panfrost"))
      failure = "renderer";
   else
      failure = render_window(window, dc, style, &frame, &pixel);

   if (!wglMakeCurrent(NULL, NULL) && !failure)
      failure = "wglMakeCurrent_release";
out:
   if (ctx && !wglDeleteContext(ctx) && !failure)
      failure = "wglDeleteContext";
   if (dc)
      ReleaseDC(window, dc);
   if (window && !DestroyWindow(window) && !failure)
      failure = "DestroyWindow";
   if (atom && !UnregisterClassA(name, wc.hInstance) && !failure)
      failure = "UnregisterClass";

   if (failure) {
      printf("WGL_WINDOW_TEST FAIL step=%s frame=%u renderer=\"%s\" pixel=0x%06x\n",
             failure, frame, renderer, pixel);
      return 1;
   }
   printf("WGL_WINDOW_TEST PASS renderer=\"%s\" frames=%u pixel=0x%06x\n",
          renderer, frame, pixel);
   return 0;
}

int
main(int argc, char **argv)
{
   if (argc == 2 && strcmp(argv[1], "--window") == 0)
      return test_window();

   HWND window = CreateWindowA("STATIC", "Panfrost", WS_POPUP,
                               0, 0, 64, 64, NULL, NULL, NULL, NULL);
   if (!window)
      return 1;
   HDC dc = GetDC(window);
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
