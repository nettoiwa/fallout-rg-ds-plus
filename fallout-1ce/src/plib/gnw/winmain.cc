#include "plib/gnw/winmain.h"

#include <stdlib.h>

#include <SDL.h>

#ifndef _WIN32
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <ucontext.h>
#include <unistd.h>
static void rgds_sigsegv_handler(int sig, siginfo_t* info, void* uctx)
{
    ucontext_t* uc = (ucontext_t*)uctx;
    void* pc = (void*)uc->uc_mcontext.pc;
    void* lr = (void*)uc->uc_mcontext.regs[30];
    Dl_info dpc = {}, dlr = {};
    dladdr(pc, &dpc);
    dladdr(lr, &dlr);
    fprintf(stderr, "[RGDS] CRASH sig=%d addr=%p pc=%p [%s+%lx %s] lr=%p [%s+%lx %s]\n",
        sig, info->si_addr,
        pc, dpc.dli_fname ? dpc.dli_fname : "?", (unsigned long)((char*)pc - (char*)dpc.dli_fbase), dpc.dli_sname ? dpc.dli_sname : "?",
        lr, dlr.dli_fname ? dlr.dli_fname : "?", (unsigned long)((char*)lr - (char*)dlr.dli_fbase), dlr.dli_sname ? dlr.dli_sname : "?");
    unsigned long* fp = (unsigned long*)uc->uc_mcontext.regs[29];
    for (int f = 0; f < 8 && fp && ((unsigned long)fp & 7) == 0; ++f) {
        void* ret = (void*)fp[1];
        Dl_info dr = {};
        dladdr(ret, &dr);
        fprintf(stderr, "  #%d %p [%s+%lx %s]\n", f, ret, dr.dli_fname ? dr.dli_fname : "?", (unsigned long)((char*)ret - (char*)dr.dli_fbase), dr.dli_sname ? dr.dli_sname : "?");
        unsigned long* next = (unsigned long*)fp[0];
        if (next <= fp) break;
        fp = next;
    }
    fflush(stderr);
    _exit(128 + sig);
}
#endif

#include "game/main.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/svga.h"

#if __APPLE__ && TARGET_OS_IOS
#include "platform/ios/paths.h"
#endif

namespace fallout {

// 0x53A290
bool GNW95_isActive = false;

#if _WIN32
// 0x53A294
HANDLE GNW95_mutex = NULL;
#endif

// 0x6B0760
char GNW95_title[256];

int main(int argc, char* argv[])
{
    int rc;

#if _WIN32
    GNW95_mutex = CreateMutexA(0, TRUE, "GNW95MUTEX");
    if (GetLastError() != ERROR_SUCCESS) {
        return 0;
    }
#endif

#if __APPLE__ && TARGET_OS_IOS
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    chdir(iOSGetDocumentsPath());
#endif

#if __APPLE__ && TARGET_OS_OSX
    char* basePath = SDL_GetBasePath();
    chdir(basePath);
    SDL_free(basePath);
#endif

#if __ANDROID__
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    chdir(SDL_AndroidGetExternalStoragePath());
#endif

#if defined(__linux__) && !defined(__ANDROID__)
    {
        struct sigaction sa = {};
        sa.sa_sigaction = rgds_sigsegv_handler;
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &sa, NULL);
        sigaction(SIGBUS, &sa, NULL);
        sigaction(SIGABRT, &sa, NULL);
    }
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
#endif

    SDL_ShowCursor(SDL_DISABLE);

    GNW95_isActive = true;
    rc = gnw_main(argc, argv);

#if _WIN32
    CloseHandle(GNW95_mutex);
#endif

    return rc;
}

} // namespace fallout

int main(int argc, char* argv[])
{
    return fallout::main(argc, argv);
}
