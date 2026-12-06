#include "ScriptCmds.h"
#include "Screenshot.h"
#include "DirectDrawInterface.h"
#include "joystickinput.h"
#include "coco3.h"
#include "Event.h"

void CloseApp();

namespace VCC
{
    void Snap(const char *name)
    {
        Screenshot::Snap(GetDisplay(), name);
    }

    void Quit()
    {
        CloseApp();
    }

    void MouseClick(int side, int button)
    {
        SetButtonStatus(side, button);
        QFRAME(10, SetButtonStatus(side, 0));
    }

    void WaitFrame(size_t frameNo)
    {
        QFRAME(frameNo, gScript.Run());
        gScript.Suspend();
    }

    void InitFunctions(ScriptCmds*s)
    {
        s->Set("snap", Snap);
        s->Set("paste", QueueText);
        s->Set("mouse-click", MouseClick);
        s->Set("wait-frame", WaitFrame);
        s->Set("quit", Quit);
    }
}