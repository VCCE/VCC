#include "ScriptCmds.h"
#include "Screenshot.h"
#include "DirectDrawInterface.h"
#include "joystickinput.h"
#include "coco3.h"
#include "Event.h"
#include "keyboard.h"
#include "tcc1014mmu.h"
#include "tcc1014graphics.h"

void CloseApp();

namespace VCC
{
    ////////////////////////////////////////////////////////////////////////////

    void Snap(const char *name)
    {
        Screenshot::Snap(GetDisplay(), name);
    }

    ////////////////////////////////////////////////////////////////////////////

    void Quit()
    {
        CloseApp();
    }

    ////////////////////////////////////////////////////////////////////////////

    void MouseClick(int side, int button)
    {
        SetButtonStatus(side, button);
        QFRAME(10, SetButtonStatus(side, 0));
    }

    ////////////////////////////////////////////////////////////////////////////

    void WaitFrame(size_t frameNo)
    {
        QFRAME(frameNo, gScript.Run());
        gScript.Suspend();
    }

    ////////////////////////////////////////////////////////////////////////////

    void WaitMemByte(size_t address, uint8_t value)
    {
        if (SafeMemRead8((uint16_t)address) != value)
        {
            QFRAME(1, WaitMemByte(address, value));
            gScript.Suspend();
            return;
        }
        gScript.Run();
    }

    ////////////////////////////////////////////////////////////////////////////

    void WaitMemWord(size_t address, uint16_t value)
    {
        if (SafeMemRead8((uint16_t)address) != ((value >> 8) & 0xFF) &&
            SafeMemRead8((uint16_t)address + 1) != (value & 0xFF))
        {
            QFRAME(1, WaitMemWord(address, value));
            gScript.Suspend();
            return;
        }
        gScript.Run();
    }

    ////////////////////////////////////////////////////////////////////////////

    void ToggleArtifacts()
    {
        gGimeGpu.FlipArtifacts();
    }

    ////////////////////////////////////////////////////////////////////////////

    void ToggleMonitorType()
    {
        auto t = (bool)gGimeGpu.SetMonitorType(QUERY);
        gGimeGpu.SetMonitorType(!t);
    }
    
    ////////////////////////////////////////////////////////////////////////////

    const int KEY_CLICK_SPEED_DEFAULT = 10;
    int gKeyClickSpeed = KEY_CLICK_SPEED_DEFAULT;
    void KeyClick(int code)
    {
        vccKeyboardHandleKey(code, kEventKeyDown);
        QFRAME(gKeyClickSpeed, vccKeyboardHandleKey(code, kEventKeyUp));
    }

    ////////////////////////////////////////////////////////////////////////////

    void KeyClickSpeed(int frames)
    {
        gKeyClickSpeed = frames > 0 ? frames : KEY_CLICK_SPEED_DEFAULT;
    }

    ////////////////////////////////////////////////////////////////////////////

    void InitFunctions(ScriptCmds*s)
    {
        s->Set("snap", Snap);
        s->Set("paste", QueueText);
        s->Set("mouse-click", MouseClick);
        s->Set("key-click", KeyClick);
        s->Set("key-click-speed", KeyClickSpeed);
        s->Set("wait-frame", WaitFrame);
        s->Set("wait-mem-byte", WaitMemByte);
        s->Set("wait-mem-word", WaitMemWord);
        s->Set("toggle-artifacts", ToggleArtifacts);
        s->Set("toggle-monitor", ToggleMonitorType);
        s->Set("quit", Quit);
    }
}