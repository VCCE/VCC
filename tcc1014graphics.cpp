/*
Copyright 2015 by Joseph Forgione
This file is part of VCC (Virtual Color Computer).

    VCC (Virtual Color Computer) is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    VCC (Virtual Color Computer) is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with VCC (Virtual Color Computer).  If not, see <http://www.gnu.org/licenses/>.
*/

#include <Windows.h>
#include "BuildConfig.h"
#include "defines.h"
#include "tcc1014graphics.h"
#include "tcc1014registers.h"
#include "gimex.h"
#include "ddraw.h"
#include "coco3.h"
#include "cc2font.h"
#include "cc3font.h"
#include "config.h"
#include "DirectDrawInterface.h"
#include <vcc/util/logger.h>
#include "math.h"
#include <stdio.h>
#include <CommCtrl.h>	// Windows common controls
#include "Event.h"

// Line of the font to draw on a line of 32 column text. The letters are
// one line higher in their cell on a CoCo 3 than in the font data, where
// the last line of every character is blank. Block graphics are not moved.
static int TextFontLine(int line)
{
	line = line % 12;
	return line < 11 ? line + 1 : line;
}

#if USE_NEWTIMING

void (GimeGpu::* DrawTopBoarder[4])(SystemState*) = { &GimeGpu::DrawTopBoarder8,&GimeGpu::DrawTopBoarder16,&GimeGpu::DrawTopBoarder24,&GimeGpu::DrawTopBoarder32 };
void (GimeGpu::* DrawBottomBoarder[4])(SystemState*) = { &GimeGpu::DrawBottomBoarder8,&GimeGpu::DrawBottomBoarder16,&GimeGpu::DrawBottomBoarder24,&GimeGpu::DrawBottomBoarder32 };
void (GimeGpu::* UpdateScreen[4])(SystemState*) = { &GimeGpu::UpdateScreen8,&GimeGpu::UpdateScreen16,&GimeGpu::UpdateScreen24,&GimeGpu::UpdateScreen32 };

GimeGpu::GimeGpu()
{
	mImmediate = true;
	mClockVSyncFall = 0;
	mClockHSync = 0;
	mLineCount = 0;
	mTimerCount = 0;
	mTimer = 0;
	mTimerSet = 0;
	mFrameFinished = 0;
	mLeftDraw = 0;
	mRightEdge = 0;
	mLeftEdge = 0;
}

GimeGpu::GimeGpu(SyncFunction hSync, SyncFunction vSync)
{
	mImmediate = false;
	mHSync = hSync;
	mVSync = vSync;
	mClockVSyncFall = 0;
	mClockHSync = 0;
	mLineCount = 0;
	mTimerCount = 0;
	mTimer = 0;
	mTimerSet = 0;
	mFrameFinished = 0;
	mLeftDraw = 0;
	mRightEdge = 0;
	mLeftEdge = 0;
}

void GimeGpu::Close()
{
	GimeReset();
	mCpuLine.Data.swap(UpdateVector());
	mHSync = nullptr;
	mVSync = nullptr;
}

void GimeGpu::SetTimer(unsigned int time)
{
	mTimer = time;
}

void GimeGpu::TimerRetrigger()
{
	// |...|...|...|...|...|...|...|...|...
	// 0   1   2   3   4   5   6   7   8
	// 0               1               2
	extern unsigned int TimerClockRate;
	using namespace VCC; // TODO move Gime to VCC

	const unsigned int timerOffset = GimeTimerOffset(); // 1 = Gime'87, 2 = Gime'86
	mTimerCount = mTimer > 0 ? mTimer + timerOffset : 0;

	auto log = [](const char* f, auto ...v)
	{
		if (!EmuState.Debugger.IsTracingEnabled()) return;
		char tmp[80];
		sprintf(tmp, f, v...);
		EmuState.Debugger.TraceCaptureScreenEvent(VCC::TraceEvent::ScreenReg, 0, 0, tmp);
	};

	log("Timer Start: %d", mTimerCount);

	if (TimerClockRate)
	{
		if (mTimerCount > 0)
			VCC::gEvents.ReQueue(mTimerCount * 4, [=]() { TimerInterrupt(CLK_TIMER_IRQ_ISSUE_DELAY); }, ET_TIMER);
		else
			VCC::gEvents.Erase(ET_TIMER);
	}
	else if (mTimerCount > 0)
		mTimerSet = false;
}

void GimeGpu::TimerInterrupt(int delay)
{
	if (delay)
		VCC::gEvents.Queue(delay, GimeAssertTimerInterupt);
	else
		GimeAssertTimerInterupt();
	TimerRetrigger();
}

void GimeGpu::DecrementTimerAndSet()
{
	extern unsigned int TimerClockRate;
	if (TimerClockRate) return;
	if (mTimerSet) return;
	if (mTimerCount > 0)
	{
		if (--mTimerCount == 0)
		{
			mTimerSet = true;
		}
	}
}

//
// Actually do the timer restart
//
void GimeGpu::TimerRestart()
{
	TimerRetrigger();
	DecrementTimerAndSet();
}

//
// Public: Called when 0x94 written
//
void GimeGpu::ResetTimer()
{
	// after writing new timer value, restart but not immediately.
	VCC::gEvents.Queue(CLK_TIMER_IRQ_RESET_DELAY, [=]() { TimerRestart(); });
}


void GimeGpu::DrawTopBorder() { (gGimeGpu.*DrawTopBoarder[EmuState.BitDepth])(&EmuState); }
void GimeGpu::DrawActiveArea() { (gGimeGpu.*UpdateScreen[EmuState.BitDepth])(&EmuState); }
void GimeGpu::DrawBottomBorder() { (gGimeGpu.*DrawBottomBoarder[EmuState.BitDepth])(&EmuState); }

void GimeGpu::DrawRaster()
{
	size_t region[6]={7,TopOffScreen,TopBoarder,LinesperScreen,BottomBoarder,1000,};

	int r = 0;
	auto line = mLineCount;
	while (line >= region[r]) line -= region[r++];
	EmuState.LineCounter = (unsigned short)line;
	if (r == 2) DrawTopBorder();
	else if (r == 3) DrawActiveArea();
	else if (r == 4) DrawBottomBorder();
}

void GimeGpu::VSYNC(int level)
{
	if (level == 0)
	{
		EmuState.Debugger.TraceCaptureScreenEvent(VCC::TraceEvent::ScreenVSYNCLow, 0, mLineCount);
		mVSync(0);
	}
	else
	{
		EmuState.Debugger.TraceCaptureScreenEvent(VCC::TraceEvent::ScreenVSYNCHigh, 0, mLineCount);
		mVSync(1);
	}
}

void GimeGpu::HSYNC(int level)
{
	if (level == 0)
	{
		EmuState.Debugger.TraceCaptureScreenEvent(VCC::TraceEvent::ScreenHSYNCLow, 0, mLineCount);
		mHSync(0);
	}
	else
	{
		EmuState.Debugger.TraceCaptureScreenEvent(VCC::TraceEvent::ScreenHSYNCHigh, 0, mLineCount);
		mHSync(1);
	}
}

void GimeGpu::VSyncFall() 
{
	using namespace VCC;

	// do vsync fall and queue rise event 4 lines later
	VSYNC(0); 
	gEvents.Queue(CLK_LINE*4, [=]() { VSYNC(1); });
}

void GimeGpu::VBlank()
{
	if (mLineCount == VIDEO_LINES)
	{
		VSyncFall();
		mLineCount = 0;
		StartofVidram = NewStartofVidram;
	}
	// if reached end of visible area, do gime vsync interrupt
	else if (mLineCount == 7 + TopOffScreen + TopBoarder + LinesperScreen)
	{
		GimeAssertVertInterupt();
		InVBlank = true;
	}
	else if (mLineCount == 7 + TopOffScreen + TopBoarder)
	{
		InVBlank = false;
	}
}

void GimeGpu::HSyncQueueEvents(int offset)
{
	using namespace VCC;

	auto now = gEvents.GetClocks();

	// queue next hsync fall, rise and gime hsync interrupt
	gEvents.Queue(CLK_LINE, [=]() { HSyncFall(); });
	gEvents.Queue(CLK_HSYNC, [=]() { HSYNC(1); });
	gEvents.Queue(mLeftEdge - 8, [=]() { Hoffset = NewHoffset; InHBlank = false; });
	gEvents.Queue(mClockHSync, [=]() { InHBlank = true; GimeAssertHorzInterupt(); });
	gEvents.Queue(mClockVSyncFall, [=]() { VBlank(); });
}

void GimeGpu::HSyncFall()
{
	auto log = [](const char* f, auto ...v)
	{
		if (!EmuState.Debugger.IsTracingEnabled()) return;
		char tmp[80];
		sprintf(tmp, f, v...);
		EmuState.Debugger.TraceCaptureScreenEvent(VCC::TraceEvent::ScreenReg, 0, 0, tmp);
	};

	using namespace VCC;

	// is timer set to trigger?
	if (mTimerSet) TimerInterrupt(0);

	// decrement timer just before end of line
	extern unsigned int TimerClockRate;
	if (!TimerClockRate)
		gEvents.Queue(CLK_TIMER_DECR_DELAY, [=]() { DecrementTimerAndSet(); });

	// horizontal sync fall event
	HSYNC(0);

	// end line, raster it, begin new line
	EndCpuLine();
	DrawRaster();
	++mLineCount;

	if (mLineCount != VIDEO_LINES)
		BeginCpuLine();

	// queue next horizontal sync event
	HSyncQueueEvents();

	// if reached the last line, pause to present screen
	if (mLineCount == VIDEO_LINES)
	{
		// reset event base for next frame
		gEvents.Rebase();
		BeginCpuLine();
		mFrameFinished = true;
		log("=== Frame ===");
	}
}

bool GimeGpu::FrameFinished()
{
	if (mFrameFinished)
	{
		mFrameFinished = false;
		return true;
	}
	return false;
}

#else // USE_NEWTIMING

GimeGpu::GimeGpu() {}

#endif


//extern STRConfig CurrentConfig;
static unsigned char ColorValues[4]={0,85,170,255};
static unsigned char ColorTable16Bit[4]={0,10,21,31};	//Color brightness at 0 1 2 and 3 (2 bits)
static unsigned char ColorTable32Bit[4]={0,85,170,255};	
static unsigned short Afacts16[2][4]={0,0xF800,0x001F,0xFFFF,0,0x001F,0xF800,0xFFFF};
//static unsigned char Afacts8[2][4]={0,164,137,191,0,137,164,191};
static unsigned char Afacts8[2][4]={0,0xA4,0x89,0xBF,0,137,164,191};
static unsigned int Afacts32[2][4]={0,0xFF8D1F,0x0667FF,0xFFFFFF,0,0x0667FF,0xFF8D1F,0xFFFFFF};

static unsigned int ArtifactsNTSC[2][17] = {
	//rrggbb - normal blue/red colors
	0x000000, // black
	0x004000, // dark green
	0x300030, // dark purple
	0xc0e0c0, // light green
	0xeec8ee, // light purple
	0x0020a0, // dark blue
	0xc03c1e, // dark red
	0x618cff, // light blue
	0xff8f48, // light red
	0xff7800, // red
	0x0080ff, // blue
	0x64f0ff, // cyan
	0xfff0c8, // yellow
	0x00003c, // dark dark blue
	0x3c0000, // dark dark red
	0xffffff,  // white
	0x00F000, // dark green
	//rrggbb - alternate red/blue colors (but not green/purple - see To Preseve Quandric)
	0x000000, // black
	0x004000, // dark green
	0x300030, // dark purple
	0xc0e0c0, // light green
	0xeec8ee, // light purple
	0xc03c1e, // dark red
	0x0020a0, // dark blue
	0xff8f48, // light red
	0x618cff, // light blue
	0x0080ff, // blue
	0xff7800, // red
	0xfff0c8, // yellow
	0x64f0ff, // cyan
	0x3c0000, // dark dark red
	0x00003c, // dark dark blue
	0xffffff,  // white
	0x00F000 // dark green
};

// mapping of bit pattern to palette color above
// [-1-][---2bit---][---2bit---][---2bit---][-1-]
// [prev pixel][curr pixel][next pixel][o/e]
static unsigned char ArtifactsNTSCIndex[256] = {
	// group 0 - color set 1
	0, 0, 0, 0, 0, 6, 0, 2, 5, 7, 5, 7, 1, 3, 1, 11, 8, 6, 8, 14, 8, 9, 8, 9, 4, 4, 4, 15, 12, 12,
	12, 15, 5, 13, 5, 13, 13, 0, 13, 2, 10, 10, 10, 10, 10, 15, 10, 11, 3, 1, 3, 1, 15, 9, 15, 9,
	11, 11, 11, 11, 15, 15, 15, 15, 14, 0, 14, 0, 14, 6, 14, 2, 0, 7, 0, 7, 1, 3, 1, 11, 9, 6, 9,
	14, 9, 9, 9, 9, 15, 4, 15, 15, 12, 12, 12, 15, 2, 13, 2, 13, 2, 0, 2, 2, 10, 10, 10, 10, 10, 15,
	10, 11, 12, 1, 12, 1, 12, 9, 12, 9, 15, 11, 15, 11, 15, 15, 15, 15,
	// group 1 - color set 0
	0, 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 16, 0, 16, 0, 16, 16, 0, 16, 0, 16, 0, 16, 0, 16, 16, 16, 16, 16,
	16, 16, 16, 0, 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 16, 0, 16, 0, 16, 16, 0, 16, 0, 16, 0, 16, 0, 16, 16,
	16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 16, 0, 16, 0, 16, 16, 0, 16, 0, 16, 0,
	16, 0, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 16, 0, 16, 0, 16, 16,
	0, 16, 0, 16, 0, 16, 0, 16, 16, 16, 16, 16, 16, 16, 16
};

static unsigned char  PaletteLookup8[2][64];	//0 = RGB 1=comp 8BIT
static unsigned short PaletteLookup16[2][64];	//0 = RGB 1=comp 16BIT
static unsigned int   PaletteLookup32[2][64];	//0 = RGB 1=comp 32BIT


//
// FF98 bit 4 - monochrome on composite
// 0 = composite
// 1 = rgb
int GimeGpu::Pmode4MonType() const
{
	return (CC3Vmode & 0x10) ? 1 : MonType;
}

// BEGIN of 8 Bit render loop *****************************************************************************************
void GimeGpu::UpdateScreen8(SystemState *US8State)
{
	unsigned short HorzBeam = 0;
	unsigned char Pixel=0;
	unsigned char Character=0,Attributes=0;
	unsigned char TextPalette[2]={0,0};
	unsigned short WidePixel=0;
	char Pix=0,Bit=0,Sphase=0;
	char Carry1=0,Carry2=0;
	char Pcolor=0;
	const unsigned char *buffer=US8State->RamBuffer;
	unsigned short y = US8State->LineCounter;
	long Xpitch = US8State->SurfacePitch;
	Carry1=1;
	Pcolor=0;

#if USE_NEWTIMING
	if ((HorzCenter != 0))
#else
	if ((HorzCenter != 0) && (BoarderChange > 0))
#endif
		for (unsigned short x=0;x<HorzCenter;x++)
		{
			US8State->PTRsurface8[x +(((US8State->LineCounter+VertCenter)*2)*US8State->SurfacePitch)]=BoarderColor8;
			if (!US8State->ScanLines)
				US8State->PTRsurface8[x +(((US8State->LineCounter+VertCenter)*2+1)*US8State->SurfacePitch)]=BoarderColor8;
			US8State->PTRsurface8[x + (PixelsperLine * (Stretch+1)) +HorzCenter+(((US8State->LineCounter+VertCenter)*2)*US8State->SurfacePitch)]=BoarderColor8;
			if (!US8State->ScanLines)
				US8State->PTRsurface8[x + (PixelsperLine * (Stretch+1))+HorzCenter+(((US8State->LineCounter+VertCenter)*2+1)*US8State->SurfacePitch)]=BoarderColor8;
		}

	if (LinesperRow < 13)
		TagY++;

	auto pmode4MonType = Pmode4MonType();

	if (!US8State->LineCounter)
	{
		StartofVidram=NewStartofVidram;
		TagY=US8State->LineCounter;
	}

	auto rowLine = GetRowLine(y);
	auto Start = GetAddressStart(TagY);
	auto YStride = GetYStride(y, Xpitch);

	switch (MasterMode) // (GraphicsMode <<7) | (CompatMode<<6)  | ((Bpp & 3)<<4) | (Stretch & 15);
		{
			case 0: //Width 80
				Attributes=0x18;
				for (HorzBeam=0;HorzBeam<BytesperRow*ExtendedText;HorzBeam+=ExtendedText)
				{									
					Character=buffer[Start+(unsigned char)(HorzBeam+Hoffset)];
					Pixel = GetFontRowCC3(Character, rowLine);

					if (ExtendedText==2)
					{
						Attributes=buffer[Start+(unsigned char)(HorzBeam+Hoffset)+1];
						if  ((Attributes & 64) && rowLine == UnderlineRow)	//UnderLine
							Pixel=255;
						if ((!BlinkState) && !!(Attributes & 128))
							Pixel=0;
					}
					TextPalette[1]=Palette8Bit[8+((Attributes & 56)>>3)];
					TextPalette[0]=Palette8Bit[Attributes & 7];
					US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel >>7 ];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>6)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>5)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>4)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>3)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>2)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>1)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel&1];
					if (!US8State->ScanLines)
					{
						YStride-=8;
						YStride+=US8State->SurfacePitch;
						US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel >>7 ];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>6)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>5)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>4)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>3)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>2)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>1)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel&1];
						YStride-=US8State->SurfacePitch;
					}
				} 

			break;
			case 1:
			case 2: //Width 40
				Attributes=0x18;
				for (HorzBeam=0;HorzBeam<BytesperRow*ExtendedText;HorzBeam+=ExtendedText)
				{									
					Character=buffer[Start+(unsigned char)(HorzBeam+Hoffset)];
					Pixel = GetFontRowCC3(Character, rowLine);
					if (ExtendedText==2)
					{
						Attributes=buffer[Start+(unsigned char)(HorzBeam+Hoffset)+1];
						if  ((Attributes & 64) && rowLine == UnderlineRow)	//UnderLine
							Pixel=255;
						if ((!BlinkState) && !!(Attributes & 128))
							Pixel=0;
					}
					TextPalette[1]=Palette8Bit[8+((Attributes & 56)>>3)];
					TextPalette[0]=Palette8Bit[Attributes & 7];
					US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel>>7 ];
					US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel>>7 ];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>6)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>6)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>5)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>5)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>4)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>4)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>3)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>3)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>2)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>2)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>1)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>1)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel & 1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel & 1];
					if (!US8State->ScanLines)
					{
						YStride-=16;
						YStride+=US8State->SurfacePitch;
						US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel>>7 ];
						US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel>>7 ];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>6)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>6)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>5)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>5)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>4)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>4)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>3)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>3)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>2)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>2)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>1)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>1)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel & 1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel & 1];
						YStride-=US8State->SurfacePitch;
					}
				} 
			break;
//			case 0:		//Hi Res text GraphicsMode=0 CompatMode=0 Ignore Bpp and Stretch

		//	case 2:
			case 3:
			case 4:
			case 5:
			case 6:
			case 7:
			case 8:
			case 9:
			case 10:
			case 11:
			case 12:
			case 13:
			case 14:
			case 15:
			case 16:		
			case 17:		
			case 18:
			case 19:
			case 20:
			case 21:
			case 22:
			case 23:
			case 24:
			case 25:
			case 26:
			case 27:
			case 28:
			case 29:
			case 30:
			case 31:
			case 32:		
			case 33:			
			case 34:
			case 35:
			case 36:
			case 37:
			case 38:
			case 39:
			case 40:
			case 41:
			case 42:
			case 43:
			case 44:
			case 45:
			case 46:
			case 47:
			case 48:
			case 49:
			case 50:
			case 51:
			case 52:
			case 53:
			case 54:
			case 55:
			case 56:
			case 57:
			case 58:
			case 59:
			case 60:
			case 61:
			case 62:
			case 63:
				return;
				for (HorzBeam=0;HorzBeam<BytesperRow*ExtendedText;HorzBeam+=ExtendedText)
				{									
					Character=buffer[Start+(unsigned char)(HorzBeam+Hoffset)];
					if (ExtendedText==2)
						Attributes=buffer[Start+(unsigned char)(HorzBeam+Hoffset)+1];
					else
						Attributes=0x18;
					Pixel=cc3Fontdata8x12[(Character & 127) * 8 + (US8State->LineCounter%8)]; 
					if  ( (Attributes & 64) && (US8State->LineCounter%8==7) )	//UnderLine
						Pixel=255;
					if ((!BlinkState) && !!(Attributes & 128))
						Pixel=0;				
					TextPalette[1]=Palette8Bit[8+((Attributes & 56)>>3)];
					TextPalette[0]=Palette8Bit[Attributes & 7];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel & 128)/128 ];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel & 64)/64];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel & 32)/32 ];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel & 16)/16];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel & 8)/8 ];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel & 4)/4];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel & 2)/2 ];
					US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel & 1];
				} 
			break;

//******************************************************************** Low Res Text
			case 64:		//Low Res text GraphicsMode=0 CompatMode=1 Ignore Bpp and Stretch
			case 65:
			case 66:
			case 67:
			case 68:
			case 69:
			case 70:
			case 71:
			case 72:
			case 73:
			case 74:
			case 75:
			case 76:
			case 77:
			case 78:
			case 79:
			case 80:		
			case 81:		
			case 82:
			case 83:
			case 84:
			case 85:
			case 86:
			case 87:
			case 88:
			case 89:
			case 90:
			case 91:
			case 92:
			case 93:
			case 94:
			case 95:
			case 96:		
			case 97:	
			case 98:
			case 99:
			case 100:
			case 101:
			case 102:
			case 103:
			case 104:
			case 105:
			case 106:
			case 107:
			case 108:
			case 109:
			case 110:
			case 111:
			case 112:		
			case 113:			
			case 114:
			case 115:
			case 116:
			case 117:
			case 118:
			case 119:
			case 120:
			case 121:
			case 122:
			case 123:
			case 124:
			case 125:
			case 126:
			case 127:

				for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam++)
				{										
					Character=buffer[Start+(unsigned char)(HorzBeam+Hoffset)];
					switch ((Character & 192) >> 6)
					{
					case 0:
						Character = Character & 63;
						TextPalette[0]=Palette8Bit[TextBGPalette];
						TextPalette[1]=Palette8Bit[TextFGPalette];
						if (LowerCase && (Character < 32))
							Pixel=ntsc_round_fontdata8x12[(Character + 80)*12+ TextFontLine(US8State->LineCounter)];
						else
							Pixel=~ntsc_round_fontdata8x12[Character *12+ TextFontLine(US8State->LineCounter)];
					break;

					case 1:
						Character = Character & 63;
						TextPalette[0]=Palette8Bit[TextBGPalette];
						TextPalette[1]=Palette8Bit[TextFGPalette];
						Pixel=ntsc_round_fontdata8x12[Character*12+ TextFontLine(US8State->LineCounter)];
					break;

					case 2:
					case 3:
						TextPalette[1] = Palette8Bit[(Character & 112) >> 4];
						TextPalette[0] = Palette8Bit[8];
						Character = 64 + (Character & 0xF);
						Pixel=ntsc_round_fontdata8x12[Character*12+ (US8State->LineCounter%12)];
					break;

					} //END SWITCH
					US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel>>7];
					US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel>>7];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>6)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>6)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>5)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>5)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>4)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>4)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>3)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>3)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>2)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>2)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>1)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>1)&1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel & 1];
					US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel & 1];
					if (!US8State->ScanLines)
					{
						YStride-=16;
						YStride+=US8State->SurfacePitch;
						US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel>>7];
						US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel>>7];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>6)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>6)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>5)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>5)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>4)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>4)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>3)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>3)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>2)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>2)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>1)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[(Pixel>>1)&1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel & 1];
						US8State->PTRsurface8[YStride+=1]=TextPalette[Pixel & 1];
						YStride-=US8State->SurfacePitch;
					}
				
				} // Next HorzBeam

			break;

case 128+0: //Bpp=0 Sr=0 1BPP Stretch=1
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=1
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		if (!US8State->ScanLines)
		{
			YStride-=16;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
	}
}
break;
//case 192+1:
case 128+1: //Bpp=0 Sr=1 1BPP Stretch=2
case 128+2:	//Bpp=0 Sr=2 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=2
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];

		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];

		if (!US8State->ScanLines)
		{
			YStride-=32;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
	}
}
	break;

case 128+3: //Bpp=0 Sr=3 1BPP Stretch=4
case 128+4: //Bpp=0 Sr=4
case 128+5: //Bpp=0 Sr=5
case 128+6: //Bpp=0 Sr=6
for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=4
{
	WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];

	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];

	if (!US8State->ScanLines)
	{
		YStride-=64;
		YStride+=US8State->SurfacePitch;
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		YStride-=US8State->SurfacePitch;
	}
}
break;
case 128+7: //Bpp=0 Sr=7 1BPP Stretch=8 
case 128+8: //Bpp=0 Sr=8
case 128+9: //Bpp=0 Sr=9
case 128+10: //Bpp=0 Sr=10
case 128+11: //Bpp=0 Sr=11
case 128+12: //Bpp=0 Sr=12
case 128+13: //Bpp=0 Sr=13
case 128+14: //Bpp=0 Sr=14
for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=8
{
	WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];

	if (!US8State->ScanLines)
	{
		YStride-=128;
		YStride+=US8State->SurfacePitch;
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>7)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>5)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>3)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>1)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>15)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>13)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>11)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>9)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 1 & (WidePixel>>8)];
		YStride-=US8State->SurfacePitch;
	}
}
break;

case 128+15: // 2 colours, 128 or 160 bytes: no dot rate this fast, see SetupDisplay
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2)
	{
		const unsigned char color=Palette8Bit[buffer[VidMask & (Start+(unsigned char)(Hoffset+HorzBeam))]>>7];
		for (int dot=0;dot<8;dot++)
		{
			US8State->PTRsurface8[YStride+=1]=color;
			if (!US8State->ScanLines)
				US8State->PTRsurface8[YStride+Xpitch]=color;
		}
	}
break;
case 128+16: //BPP=1 Sr=0  2BPP Stretch=1
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=1
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		if (!US8State->ScanLines)
		{
			YStride-=8;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 128+17: //Bpp=1 Sr=1  2BPP Stretch=2
case 128+18: //Bpp=1 Sr=2
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=2
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];

		if (!US8State->ScanLines)
		{
			YStride-=16;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 128+19: //Bpp=1 Sr=3  2BPP Stretch=4
case 128+20: //Bpp=1 Sr=4
case 128+21: //Bpp=1 Sr=5
case 128+22: //Bpp=1 Sr=6
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=4
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];

		if (!US8State->ScanLines)
		{
			YStride-=32;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 128+23: //Bpp=1 Sr=7  2BPP Stretch=8
case 128+24: //Bpp=1 Sr=8
case 128+25: //Bpp=1 Sr=9 
case 128+26: //Bpp=1 Sr=10 
case 128+27: //Bpp=1 Sr=11 
case 128+28: //Bpp=1 Sr=12 
case 128+29: //Bpp=1 Sr=13 
case 128+30: //Bpp=1 Sr=14
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=8
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];

		if (!US8State->ScanLines)
		{
			YStride-=64;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
		}
	}
break;
	
case 128+31: //Bpp=1 Sr=15 2BPP Stretch=16 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=16
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];

		if (!US8State->ScanLines)
		{
			YStride-=128;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>6)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>2)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>14)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>10)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 3 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 128+32: //Bpp=2 Sr=0 4BPP Stretch=1
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=1
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		if (!US8State->ScanLines)
		{
			YStride-=4;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 128+33: //Bpp=2 Sr=1 4BPP Stretch=2 
case 128+34: //Bpp=2 Sr=2
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=2
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		if (!US8State->ScanLines)
		{
			YStride-=8;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 128+35: //Bpp=2 Sr=3 4BPP Stretch=4
case 128+36: //Bpp=2 Sr=4 
case 128+37: //Bpp=2 Sr=5 
case 128+38: //Bpp=2 Sr=6 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=4
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];

		if (!US8State->ScanLines)
		{
			YStride-=16;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 128+39: //Bpp=2 Sr=7 4BPP Stretch=8
case 128+40: //Bpp=2 Sr=8 
case 128+41: //Bpp=2 Sr=9 
case 128+42: //Bpp=2 Sr=10 
case 128+43: //Bpp=2 Sr=11 
case 128+44: //Bpp=2 Sr=12 
case 128+45: //Bpp=2 Sr=13 
case 128+46: //Bpp=2 Sr=14 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=8
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];

		if (!US8State->ScanLines)
		{
			YStride-=32;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 128+47: //Bpp=2 Sr=15 4BPP Stretch=16
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=16
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];

		if (!US8State->ScanLines)
		{
			YStride-=64;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>4)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & WidePixel];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>12)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[ 15 & (WidePixel>>8)];
			YStride-=US8State->SurfacePitch;
		}
	}
break;	
case 128+48: //Bpp=3 Sr=0  Unsupported 
case 128+49: //Bpp=3 Sr=1 
case 128+50: //Bpp=3 Sr=2 
case 128+51: //Bpp=3 Sr=3 
case 128+52: //Bpp=3 Sr=4 
case 128+53: //Bpp=3 Sr=5 
case 128+54: //Bpp=3 Sr=6 
case 128+55: //Bpp=3 Sr=7 
case 128+56: //Bpp=3 Sr=8 
case 128+57: //Bpp=3 Sr=9 
case 128+58: //Bpp=3 Sr=10 
case 128+59: //Bpp=3 Sr=11 
case 128+60: //Bpp=3 Sr=12 
case 128+61: //Bpp=3 Sr=13 
case 128+62: //Bpp=3 Sr=14 
case 128+63: //Bpp=3 Sr=15 

	return;
	break;

case 192+0: //Bpp=0 Sr=0 1BPP Stretch=1
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=1
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		if (!US8State->ScanLines)
		{
			YStride-=16;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
			YStride-=US8State->SurfacePitch;
	}
}
break;

case 192+1: //Bpp=0 Sr=1 1BPP Stretch=2
case 192+2:	//Bpp=0 Sr=2 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=2
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
//************************************************************************************
		if (!pmode4MonType && BoarderColor8 == 0xFF)
		{ //Pcolor
			for (Bit=7;Bit>=0;Bit--)
			{
				Pix=(1 & (WidePixel>>Bit) );
				Sphase= (Carry2<<2)|(Carry1<<1)|Pix;
				switch(Sphase)
				{
				case 0:
				case 4:
				case 6:
					Pcolor=0;
					break;
				case 1:
				case 5:
					Pcolor=(Bit &1)+1;
					break;
				case 2:
				//	Pcolor=(!(Bit &1))+1; Use last color
					break;
				case 3:
					Pcolor=3;
					US8State->PTRsurface8[YStride-1]=Afacts8[ColorInvert][3];
					if (!US8State->ScanLines)
						US8State->PTRsurface8[YStride+US8State->SurfacePitch-1]=Afacts8[ColorInvert][3];
					US8State->PTRsurface8[YStride]=Afacts8[ColorInvert][3];
					if (!US8State->ScanLines)
						US8State->PTRsurface8[YStride+US8State->SurfacePitch]=Afacts8[ColorInvert][3];
					break;
				case 7:
					Pcolor=3;
					break;
				} //END Switch

				US8State->PTRsurface8[YStride+=1]=Afacts8[ColorInvert][Pcolor];
				if (!US8State->ScanLines)
					US8State->PTRsurface8[YStride+US8State->SurfacePitch]=Afacts8[ColorInvert][Pcolor];
				US8State->PTRsurface8[YStride+=1]=Afacts8[ColorInvert][Pcolor];
				if (!US8State->ScanLines)
					US8State->PTRsurface8[YStride+US8State->SurfacePitch]=Afacts8[ColorInvert][Pcolor];
				Carry2=Carry1;
				Carry1=Pix;
			}

			for (Bit=15;Bit>=8;Bit--)
			{
				Pix=(1 & (WidePixel>>Bit) );
				Sphase= (Carry2<<2)|(Carry1<<1)|Pix;
				switch(Sphase)
				{
				case 0:
				case 4:
				case 6:
					Pcolor=0;
					break;
				case 1:
				case 5:
					Pcolor=(Bit &1)+1;
					break;
				case 2:
				//	Pcolor=(!(Bit &1))+1; Use last color
					break;
				case 3:
					Pcolor=3;
					US8State->PTRsurface8[YStride-1]=Afacts8[ColorInvert][3];
					if (!US8State->ScanLines)
						US8State->PTRsurface8[YStride+US8State->SurfacePitch-1]=Afacts8[ColorInvert][3];
					US8State->PTRsurface8[YStride]=Afacts8[ColorInvert][3];
					if (!US8State->ScanLines)
						US8State->PTRsurface8[YStride+US8State->SurfacePitch]=Afacts8[ColorInvert][3];
					break;
				case 7:
					Pcolor=3;
					break;
				} //END Switch

				US8State->PTRsurface8[YStride+=1]=Afacts8[ColorInvert][Pcolor];
				if (!US8State->ScanLines)
					US8State->PTRsurface8[YStride+US8State->SurfacePitch]=Afacts8[ColorInvert][Pcolor];
				US8State->PTRsurface8[YStride+=1]=Afacts8[ColorInvert][Pcolor];
				if (!US8State->ScanLines)
					US8State->PTRsurface8[YStride+US8State->SurfacePitch]=Afacts8[ColorInvert][Pcolor];
				Carry2=Carry1;
				Carry1=Pix;
			}

		}
			else
			{
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
			if (!US8State->ScanLines)
			{
				YStride-=32;
				YStride+=US8State->SurfacePitch;
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
				US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
				YStride-=US8State->SurfacePitch;
			}
		}

}
	break;

case 192+3: //Bpp=0 Sr=3 1BPP Stretch=4
case 192+4: //Bpp=0 Sr=4
case 192+5: //Bpp=0 Sr=5
case 192+6: //Bpp=0 Sr=6
for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=4
{
	WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];

	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];

	if (!US8State->ScanLines)
	{
		YStride-=64;
		YStride+=US8State->SurfacePitch;
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		YStride-=US8State->SurfacePitch;
	}
}
break;
case 192+7: //Bpp=0 Sr=7 1BPP Stretch=8 
case 192+8: //Bpp=0 Sr=8
case 192+9: //Bpp=0 Sr=9
case 192+10: //Bpp=0 Sr=10
case 192+11: //Bpp=0 Sr=11
case 192+12: //Bpp=0 Sr=12
case 192+13: //Bpp=0 Sr=13
case 192+14: //Bpp=0 Sr=14
for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=8
{
	WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];

	if (!US8State->ScanLines)
	{
		YStride-=128;
		YStride+=US8State->SurfacePitch;
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		YStride-=US8State->SurfacePitch;
	}
}
break;

case 192+15: //Bpp=0 Sr=15 1BPP Stretch=16
case 192+16: //BPP=1 Sr=0  2BPP Stretch=1
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=1
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		if (!US8State->ScanLines)
		{
			YStride-=8;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 192+17: //Bpp=1 Sr=1  2BPP Stretch=2
case 192+18: //Bpp=1 Sr=2
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=2
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!US8State->ScanLines)
		{
			YStride-=16;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 192+19: //Bpp=1 Sr=3  2BPP Stretch=4
case 192+20: //Bpp=1 Sr=4
case 192+21: //Bpp=1 Sr=5
case 192+22: //Bpp=1 Sr=6
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=4
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!US8State->ScanLines)
		{
			YStride-=32;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 192+23: //Bpp=1 Sr=7  2BPP Stretch=8
case 192+24: //Bpp=1 Sr=8
case 192+25: //Bpp=1 Sr=9 
case 192+26: //Bpp=1 Sr=10 
case 192+27: //Bpp=1 Sr=11 
case 192+28: //Bpp=1 Sr=12 
case 192+29: //Bpp=1 Sr=13 
case 192+30: //Bpp=1 Sr=14
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=8
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!US8State->ScanLines)
		{
			YStride-=64;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=US8State->SurfacePitch;
		}
	}
break;
	
case 192+31: //Bpp=1 Sr=15 2BPP Stretch=16 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=16
	{
		WidePixel=US8State->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!US8State->ScanLines)
		{
			YStride-=128;
			YStride+=US8State->SurfacePitch;
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & WidePixel)];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			US8State->PTRsurface8[YStride+=1]=Palette8Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=US8State->SurfacePitch;
		}
	}
break;

case 192+32: //Bpp=2 Sr=0 4BPP Stretch=1 Unsupport with Compat set
case 192+33: //Bpp=2 Sr=1 4BPP Stretch=2 
case 192+34: //Bpp=2 Sr=2
case 192+35: //Bpp=2 Sr=3 4BPP Stretch=4
case 192+36: //Bpp=2 Sr=4 
case 192+37: //Bpp=2 Sr=5 
case 192+38: //Bpp=2 Sr=6 
case 192+39: //Bpp=2 Sr=7 4BPP Stretch=8
case 192+40: //Bpp=2 Sr=8 
case 192+41: //Bpp=2 Sr=9 
case 192+42: //Bpp=2 Sr=10 
case 192+43: //Bpp=2 Sr=11 
case 192+44: //Bpp=2 Sr=12 
case 192+45: //Bpp=2 Sr=13 
case 192+46: //Bpp=2 Sr=14 
case 192+47: //Bpp=2 Sr=15 4BPP Stretch=16
case 192+48: //Bpp=3 Sr=0  Unsupported 
case 192+49: //Bpp=3 Sr=1 
case 192+50: //Bpp=3 Sr=2 
case 192+51: //Bpp=3 Sr=3 
case 192+52: //Bpp=3 Sr=4 
case 192+53: //Bpp=3 Sr=5 
case 192+54: //Bpp=3 Sr=6 
case 192+55: //Bpp=3 Sr=7 
case 192+56: //Bpp=3 Sr=8 
case 192+57: //Bpp=3 Sr=9 
case 192+58: //Bpp=3 Sr=10 
case 192+59: //Bpp=3 Sr=11 
case 192+60: //Bpp=3 Sr=12 
case 192+61: //Bpp=3 Sr=13 
case 192+62: //Bpp=3 Sr=14 
case 192+63: //Bpp=3 Sr=15 
	return;
	break;

			} //END SWITCH
	return;
}
// END of 8 Bit render loop *****************************************************************************************


// BEGIN of 16 Bit render loop *****************************************************************************************
void GimeGpu::UpdateScreen16(SystemState *USState16)
{
	unsigned short HorzBeam = 0;
	unsigned char Pixel=0;
	unsigned char Character=0,Attributes=0;
	unsigned short TextPalette[2]={0,0};
	unsigned short WidePixel=0;
	char Pix=0,Bit=0,Sphase=0;
	char Carry2=0;
	unsigned short y = USState16->LineCounter;
	long Xpitch = USState16->SurfacePitch;
	char Pcolor=0;
	char Carry1=1;

#if USE_NEWTIMING
	if ((HorzCenter != 0))
#else
	if ( (HorzCenter!=0) && (BoarderChange>0) )

#endif
		for (unsigned short x=0;x<HorzCenter;x++)
		{
			USState16->PTRsurface16[x +(((USState16->LineCounter+VertCenter)*2)*(USState16->SurfacePitch))]=BoarderColor16;
			if (!USState16->ScanLines)
				USState16->PTRsurface16[x +(((USState16->LineCounter+VertCenter)*2+1)*(USState16->SurfacePitch))]=BoarderColor16;
			USState16->PTRsurface16[x + (PixelsperLine * (Stretch+1)) +HorzCenter+(((USState16->LineCounter+VertCenter)*2)*(USState16->SurfacePitch))]=BoarderColor16;
			if (!USState16->ScanLines)
				USState16->PTRsurface16[x + (PixelsperLine * (Stretch+1))+HorzCenter+(((USState16->LineCounter+VertCenter)*2+1)*(USState16->SurfacePitch))]=BoarderColor16;
		}

	if (LinesperRow < 13)
		TagY++;

	auto pmode4MonType = Pmode4MonType();

	if (!y)
	{
		StartofVidram=NewStartofVidram;
		TagY=y;
	}

	auto rowLine = GetRowLine(y);
	auto Start = GetAddressStart(TagY);
	auto YStride = GetYStride(y, Xpitch);

	switch (MasterMode) // (GraphicsMode <<7) | (CompatMode<<6)  | ((Bpp & 3)<<4) | (Stretch & 15);
		{
			case 0: //Width 80
				Attributes=0x18;
				for (HorzBeam=0;HorzBeam<BytesperRow*ExtendedText;HorzBeam+=ExtendedText)
				{									
					Character=USState16->RamBuffer[VidMask & (Start+(unsigned char)(HorzBeam+Hoffset))];
					Pixel = GetFontRowCC3(Character, rowLine);

					if (ExtendedText==2)
					{
						Attributes=USState16->RamBuffer[VidMask &(Start+(unsigned char)(HorzBeam+Hoffset)+1)];
						if  ((Attributes & 64) && rowLine == UnderlineRow)	//UnderLine
							Pixel=255;
						if ((!BlinkState) && !!(Attributes & 128))
							Pixel=0;
					}
					TextPalette[1]=Palette16Bit[8+((Attributes & 56)>>3)];
					TextPalette[0]=Palette16Bit[Attributes & 7];
					USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel >>7 ];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>6)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>5)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>4)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>3)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>2)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>1)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel&1];
					if (!USState16->ScanLines)
					{
						YStride-=8;
						YStride+=USState16->SurfacePitch;
						USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel >>7 ];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>6)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>5)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>4)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>3)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>2)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>1)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel&1];
						YStride-=USState16->SurfacePitch;
					}
				} 

			break;
			case 1:
			case 2: //Width 40
				Attributes=0x18;
				for (HorzBeam=0;HorzBeam<BytesperRow*ExtendedText;HorzBeam+=ExtendedText)
				{									
					Character=USState16->RamBuffer[VidMask &(Start+(unsigned char)(HorzBeam+Hoffset))];
					Pixel = GetFontRowCC3(Character, rowLine);
					if (ExtendedText==2)
					{
						Attributes=USState16->RamBuffer[VidMask &(Start+(unsigned char)(HorzBeam+Hoffset)+1)];
						if  ((Attributes & 64) && rowLine == UnderlineRow)	//UnderLine
							Pixel=255;
						if ((!BlinkState) && !!(Attributes & 128))
							Pixel=0;
					}
					TextPalette[1]=Palette16Bit[8+((Attributes & 56)>>3)];
					TextPalette[0]=Palette16Bit[Attributes & 7];
					USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel>>7 ];
					USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel>>7 ];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>6)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>6)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>5)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>5)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>4)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>4)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>3)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>3)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>2)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>2)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>1)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>1)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel & 1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel & 1];
					if (!USState16->ScanLines)
					{
						YStride-=16;
						YStride+=USState16->SurfacePitch;
						USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel>>7 ];
						USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel>>7 ];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>6)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>6)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>5)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>5)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>4)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>4)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>3)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>3)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>2)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>2)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>1)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>1)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel & 1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel & 1];
						YStride-=USState16->SurfacePitch;
					}
				} 
			break;
//			case 0:		//Hi Res text GraphicsMode=0 CompatMode=0 Ignore Bpp and Stretch

		//	case 2:
			case 3:
			case 4:
			case 5:
			case 6:
			case 7:
			case 8:
			case 9:
			case 10:
			case 11:
			case 12:
			case 13:
			case 14:
			case 15:
			case 16:		
			case 17:		
			case 18:
			case 19:
			case 20:
			case 21:
			case 22:
			case 23:
			case 24:
			case 25:
			case 26:
			case 27:
			case 28:
			case 29:
			case 30:
			case 31:
			case 32:		
			case 33:			
			case 34:
			case 35:
			case 36:
			case 37:
			case 38:
			case 39:
			case 40:
			case 41:
			case 42:
			case 43:
			case 44:
			case 45:
			case 46:
			case 47:
			case 48:
			case 49:
			case 50:
			case 51:
			case 52:
			case 53:
			case 54:
			case 55:
			case 56:
			case 57:
			case 58:
			case 59:
			case 60:
			case 61:
			case 62:
			case 63:
				return;
				for (HorzBeam=0;HorzBeam<BytesperRow*ExtendedText;HorzBeam+=ExtendedText)
				{									
					Character=USState16->RamBuffer[VidMask & (Start+(unsigned char)(HorzBeam+Hoffset))];
					if (ExtendedText==2)
						Attributes=USState16->RamBuffer[VidMask &(Start+(unsigned char)(HorzBeam+Hoffset)+1)];
					else
						Attributes=0x18;
					Pixel=cc3Fontdata8x12[(Character & 127) * 8 + (USState16->LineCounter%8)]; 
					if  ( (Attributes & 64) && (USState16->LineCounter%8==7) )	//UnderLine
						Pixel=255;
					if ((!BlinkState) && !!(Attributes & 128))
						Pixel=0;				
					TextPalette[1]=Palette16Bit[8+((Attributes & 56)>>3)];
					TextPalette[0]=Palette16Bit[Attributes & 7];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel & 128)/128 ];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel & 64)/64];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel & 32)/32 ];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel & 16)/16];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel & 8)/8 ];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel & 4)/4];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel & 2)/2 ];
					USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel & 1];
				} 
			break;

//******************************************************************** Low Res Text
			case 64:		//Low Res text GraphicsMode=0 CompatMode=1 Ignore Bpp and Stretch
			case 65:
			case 66:
			case 67:
			case 68:
			case 69:
			case 70:
			case 71:
			case 72:
			case 73:
			case 74:
			case 75:
			case 76:
			case 77:
			case 78:
			case 79:
			case 80:		
			case 81:		
			case 82:
			case 83:
			case 84:
			case 85:
			case 86:
			case 87:
			case 88:
			case 89:
			case 90:
			case 91:
			case 92:
			case 93:
			case 94:
			case 95:
			case 96:		
			case 97:	
			case 98:
			case 99:
			case 100:
			case 101:
			case 102:
			case 103:
			case 104:
			case 105:
			case 106:
			case 107:
			case 108:
			case 109:
			case 110:
			case 111:
			case 112:		
			case 113:			
			case 114:
			case 115:
			case 116:
			case 117:
			case 118:
			case 119:
			case 120:
			case 121:
			case 122:
			case 123:
			case 124:
			case 125:
			case 126:
			case 127:

				for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam++)
				{										
					Character=USState16->RamBuffer[VidMask & (Start+(unsigned char)(HorzBeam+Hoffset))];
					switch ((Character & 192) >> 6)
					{
					case 0:
						Character = Character & 63;
						TextPalette[0]=Palette16Bit[TextBGPalette];
						TextPalette[1]=Palette16Bit[TextFGPalette];
						if (LowerCase && (Character < 32))
							Pixel=ntsc_round_fontdata8x12[(Character + 80 )*12+ TextFontLine(USState16->LineCounter)];
						else
							Pixel=~ntsc_round_fontdata8x12[Character*12+ TextFontLine(USState16->LineCounter)];
					break;

					case 1:
						Character = Character & 63;
						TextPalette[0]=Palette16Bit[TextBGPalette];
						TextPalette[1]=Palette16Bit[TextFGPalette];
						Pixel=ntsc_round_fontdata8x12[Character*12+ TextFontLine(USState16->LineCounter)];
					break;

					case 2:
					case 3:
						TextPalette[1] = Palette16Bit[(Character & 112) >> 4];
						TextPalette[0] = Palette16Bit[8];
						Character = 64 + (Character & 0xF);
						Pixel=ntsc_round_fontdata8x12[Character*12+ (USState16->LineCounter%12)];
					break;

					} //END SWITCH
					USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel>>7];
					USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel>>7];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>6)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>6)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>5)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>5)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>4)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>4)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>3)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>3)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>2)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>2)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>1)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>1)&1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel & 1];
					USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel & 1];
					if (!USState16->ScanLines)
					{
						YStride-=16;
						YStride+=USState16->SurfacePitch;
						USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel>>7 ];
						USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel>>7 ];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>6)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>6)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>5)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>5)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>4)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>4)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>3)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>3)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>2)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>2)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>1)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[(Pixel>>1)&1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel & 1];
						USState16->PTRsurface16[YStride+=1]=TextPalette[Pixel & 1];
						YStride-=USState16->SurfacePitch;
					}
				
				} // Next HorzBeam

			break;
case 128+0: //Bpp=0 Sr=0 1BPP Stretch=1

	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=1
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		if (!USState16->ScanLines)
		{
			YStride-=16;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
	}
}
break;
//case 192+1:
case 128+1: //Bpp=0 Sr=1 1BPP Stretch=2
case 128+2:	//Bpp=0 Sr=2 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=2
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];

		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];

		if (!USState16->ScanLines)
		{
			YStride-=32;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
	}
}
	break;

case 128+3: //Bpp=0 Sr=3 1BPP Stretch=4
case 128+4: //Bpp=0 Sr=4
case 128+5: //Bpp=0 Sr=5
case 128+6: //Bpp=0 Sr=6
for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=4
{
	WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];

	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];

	if (!USState16->ScanLines)
	{
		YStride-=64;
		YStride+=USState16->SurfacePitch;
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		YStride-=USState16->SurfacePitch;
	}
}
break;
case 128+7: //Bpp=0 Sr=7 1BPP Stretch=8 
case 128+8: //Bpp=0 Sr=8
case 128+9: //Bpp=0 Sr=9
case 128+10: //Bpp=0 Sr=10
case 128+11: //Bpp=0 Sr=11
case 128+12: //Bpp=0 Sr=12
case 128+13: //Bpp=0 Sr=13
case 128+14: //Bpp=0 Sr=14
for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=8
{
	WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];

	if (!USState16->ScanLines)
	{
		YStride-=128;
		YStride+=USState16->SurfacePitch;
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>7)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>5)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>3)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>1)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>15)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>13)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>11)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>9)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 1 & (WidePixel>>8)];
		YStride-=USState16->SurfacePitch;
	}
}
break;

case 128+15: // 2 colours, 128 or 160 bytes: no dot rate this fast, see SetupDisplay
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2)
	{
		const unsigned short color=Palette16Bit[USState16->RamBuffer[VidMask & (Start+(unsigned char)(Hoffset+HorzBeam))]>>7];
		for (int dot=0;dot<8;dot++)
		{
			USState16->PTRsurface16[YStride+=1]=color;
			if (!USState16->ScanLines)
				USState16->PTRsurface16[YStride+Xpitch]=color;
		}
	}
break;
case 128+16: //BPP=1 Sr=0  2BPP Stretch=1
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=1
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		if (!USState16->ScanLines)
		{
			YStride-=8;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 128+17: //Bpp=1 Sr=1  2BPP Stretch=2
case 128+18: //Bpp=1 Sr=2
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=2
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];

		if (!USState16->ScanLines)
		{
			YStride-=16;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 128+19: //Bpp=1 Sr=3  2BPP Stretch=4
case 128+20: //Bpp=1 Sr=4
case 128+21: //Bpp=1 Sr=5
case 128+22: //Bpp=1 Sr=6
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=4
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];

		if (!USState16->ScanLines)
		{
			YStride-=32;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 128+23: //Bpp=1 Sr=7  2BPP Stretch=8
case 128+24: //Bpp=1 Sr=8
case 128+25: //Bpp=1 Sr=9 
case 128+26: //Bpp=1 Sr=10 
case 128+27: //Bpp=1 Sr=11 
case 128+28: //Bpp=1 Sr=12 
case 128+29: //Bpp=1 Sr=13 
case 128+30: //Bpp=1 Sr=14
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=8
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];

		if (!USState16->ScanLines)
		{
			YStride-=64;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
		}
	}
break;
	
case 128+31: //Bpp=1 Sr=15 2BPP Stretch=16 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=16
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];

		if (!USState16->ScanLines)
		{
			YStride-=128;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>6)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>2)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>14)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>10)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 3 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 128+32: //Bpp=2 Sr=0 4BPP Stretch=1
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=1
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		if (!USState16->ScanLines)
		{
			YStride-=4;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 128+33: //Bpp=2 Sr=1 4BPP Stretch=2 
case 128+34: //Bpp=2 Sr=2
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=2
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		if (!USState16->ScanLines)
		{
			YStride-=8;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 128+35: //Bpp=2 Sr=3 4BPP Stretch=4
case 128+36: //Bpp=2 Sr=4 
case 128+37: //Bpp=2 Sr=5 
case 128+38: //Bpp=2 Sr=6 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=4
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];

		if (!USState16->ScanLines)
		{
			YStride-=16;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 128+39: //Bpp=2 Sr=7 4BPP Stretch=8
case 128+40: //Bpp=2 Sr=8 
case 128+41: //Bpp=2 Sr=9 
case 128+42: //Bpp=2 Sr=10 
case 128+43: //Bpp=2 Sr=11 
case 128+44: //Bpp=2 Sr=12 
case 128+45: //Bpp=2 Sr=13 
case 128+46: //Bpp=2 Sr=14 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=8
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];

		if (!USState16->ScanLines)
		{
			YStride-=32;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 128+47: //Bpp=2 Sr=15 4BPP Stretch=16
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=16
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];

		if (!USState16->ScanLines)
		{
			YStride-=64;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>4)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & WidePixel];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>12)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[ 15 & (WidePixel>>8)];
			YStride-=USState16->SurfacePitch;
		}
	}
break;	
case 128+48: //Bpp=3 Sr=0  Unsupported 
case 128+49: //Bpp=3 Sr=1 
case 128+50: //Bpp=3 Sr=2 
case 128+51: //Bpp=3 Sr=3 
case 128+52: //Bpp=3 Sr=4 
case 128+53: //Bpp=3 Sr=5 
case 128+54: //Bpp=3 Sr=6 
case 128+55: //Bpp=3 Sr=7 
case 128+56: //Bpp=3 Sr=8 
case 128+57: //Bpp=3 Sr=9 
case 128+58: //Bpp=3 Sr=10 
case 128+59: //Bpp=3 Sr=11 
case 128+60: //Bpp=3 Sr=12 
case 128+61: //Bpp=3 Sr=13 
case 128+62: //Bpp=3 Sr=14 
case 128+63: //Bpp=3 Sr=15 

	return;
	break;
//	XXXXXXXXXXXXXXXXXXXXXX;
case 192+0: //Bpp=0 Sr=0 1BPP Stretch=1
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=1
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		if (!USState16->ScanLines)
		{
			YStride-=16;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
			YStride-=USState16->SurfacePitch;
	}
}
break;

case 192+1: //Bpp=0 Sr=1 1BPP Stretch=2
case 192+2:	//Bpp=0 Sr=2 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=2
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
//************************************************************************************
		if (!pmode4MonType && BoarderColor16 == 0xFFFF)
		{ //Pcolor
			for (Bit=7;Bit>=0;Bit--)
			{
				Pix=(1 & (WidePixel>>Bit) );
				Sphase= (Carry2<<2)|(Carry1<<1)|Pix;
				switch(Sphase)
				{
				case 0:
				case 4:
				case 6:
					Pcolor=0;
					break;
				case 1:
				case 5:
					Pcolor=(Bit &1)+1;
					break;
				case 2:
				//	Pcolor=(!(Bit &1))+1; Use last color
					break;
				case 3:
					Pcolor=3;
					USState16->PTRsurface16[YStride-1]=Afacts16[ColorInvert][3];
					if (!USState16->ScanLines)
						USState16->PTRsurface16[YStride+USState16->SurfacePitch-1]=Afacts16[ColorInvert][3];
					USState16->PTRsurface16[YStride]=Afacts16[ColorInvert][3];
					if (!USState16->ScanLines)
						USState16->PTRsurface16[YStride+USState16->SurfacePitch]=Afacts16[ColorInvert][3];
					break;
				case 7:
					Pcolor=3;
					break;
				} //END Switch

				USState16->PTRsurface16[YStride+=1]=Afacts16[ColorInvert][Pcolor];
				if (!USState16->ScanLines)
					USState16->PTRsurface16[YStride+USState16->SurfacePitch]=Afacts16[ColorInvert][Pcolor];
				USState16->PTRsurface16[YStride+=1]=Afacts16[ColorInvert][Pcolor];
				if (!USState16->ScanLines)
					USState16->PTRsurface16[YStride+USState16->SurfacePitch]=Afacts16[ColorInvert][Pcolor];
				Carry2=Carry1;
				Carry1=Pix;
			}

			for (Bit=15;Bit>=8;Bit--)
			{
				Pix=(1 & (WidePixel>>Bit) );
				Sphase= (Carry2<<2)|(Carry1<<1)|Pix;
				switch(Sphase)
				{
				case 0:
				case 4:
				case 6:
					Pcolor=0;
					break;
				case 1:
				case 5:
					Pcolor=(Bit &1)+1;
					break;
				case 2:
				//	Pcolor=(!(Bit &1))+1; Use last color
					break;
				case 3:
					Pcolor=3;
					USState16->PTRsurface16[YStride-1]=Afacts16[ColorInvert][3];
					if (!USState16->ScanLines)
						USState16->PTRsurface16[YStride+USState16->SurfacePitch-1]=Afacts16[ColorInvert][3];
					USState16->PTRsurface16[YStride]=Afacts16[ColorInvert][3];
					if (!USState16->ScanLines)
						USState16->PTRsurface16[YStride+USState16->SurfacePitch]=Afacts16[ColorInvert][3];
					break;
				case 7:
					Pcolor=3;
					break;
				} //END Switch

				USState16->PTRsurface16[YStride+=1]=Afacts16[ColorInvert][Pcolor];
				if (!USState16->ScanLines)
					USState16->PTRsurface16[YStride+USState16->SurfacePitch]=Afacts16[ColorInvert][Pcolor];
				USState16->PTRsurface16[YStride+=1]=Afacts16[ColorInvert][Pcolor];
				if (!USState16->ScanLines)
					USState16->PTRsurface16[YStride+USState16->SurfacePitch]=Afacts16[ColorInvert][Pcolor];
				Carry2=Carry1;
				Carry1=Pix;
			}

		}
			else
			{
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
			if (!USState16->ScanLines)
			{
				YStride-=32;
				YStride+=USState16->SurfacePitch;
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
				USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
				YStride-=USState16->SurfacePitch;
			}
		}

}
	break;

case 192+3: //Bpp=0 Sr=3 1BPP Stretch=4
case 192+4: //Bpp=0 Sr=4
case 192+5: //Bpp=0 Sr=5
case 192+6: //Bpp=0 Sr=6
for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=4
{
	WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];

	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];

	if (!USState16->ScanLines)
	{
		YStride-=64;
		YStride+=USState16->SurfacePitch;
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		YStride-=USState16->SurfacePitch;
	}
}
break;
case 192+7: //Bpp=0 Sr=7 1BPP Stretch=8 
case 192+8: //Bpp=0 Sr=8
case 192+9: //Bpp=0 Sr=9
case 192+10: //Bpp=0 Sr=10
case 192+11: //Bpp=0 Sr=11
case 192+12: //Bpp=0 Sr=12
case 192+13: //Bpp=0 Sr=13
case 192+14: //Bpp=0 Sr=14
for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=8
{
	WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];

	if (!USState16->ScanLines)
	{
		YStride-=128;
		YStride+=USState16->SurfacePitch;
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		YStride-=USState16->SurfacePitch;
	}
}
break;

case 192+15: //Bpp=0 Sr=15 1BPP Stretch=16
case 192+16: //BPP=1 Sr=0  2BPP Stretch=1
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=1
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		if (!USState16->ScanLines)
		{
			YStride-=8;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 192+17: //Bpp=1 Sr=1  2BPP Stretch=2
case 192+18: //Bpp=1 Sr=2
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=2
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!USState16->ScanLines)
		{
			YStride-=16;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 192+19: //Bpp=1 Sr=3  2BPP Stretch=4
case 192+20: //Bpp=1 Sr=4
case 192+21: //Bpp=1 Sr=5
case 192+22: //Bpp=1 Sr=6
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=4
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!USState16->ScanLines)
		{
			YStride-=32;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 192+23: //Bpp=1 Sr=7  2BPP Stretch=8
case 192+24: //Bpp=1 Sr=8
case 192+25: //Bpp=1 Sr=9 
case 192+26: //Bpp=1 Sr=10 
case 192+27: //Bpp=1 Sr=11 
case 192+28: //Bpp=1 Sr=12 
case 192+29: //Bpp=1 Sr=13 
case 192+30: //Bpp=1 Sr=14
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=8
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!USState16->ScanLines)
		{
			YStride-=64;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=USState16->SurfacePitch;
		}
	}
break;
	
case 192+31: //Bpp=1 Sr=15 2BPP Stretch=16 
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=16
	{
		WidePixel=USState16->WRamBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!USState16->ScanLines)
		{
			YStride-=128;
			YStride+=USState16->SurfacePitch;
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & WidePixel)];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			USState16->PTRsurface16[YStride+=1]=Palette16Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=USState16->SurfacePitch;
		}
	}
break;

case 192+32: //Bpp=2 Sr=0 4BPP Stretch=1 Unsupport with Compat set
case 192+33: //Bpp=2 Sr=1 4BPP Stretch=2 
case 192+34: //Bpp=2 Sr=2
case 192+35: //Bpp=2 Sr=3 4BPP Stretch=4
case 192+36: //Bpp=2 Sr=4 
case 192+37: //Bpp=2 Sr=5 
case 192+38: //Bpp=2 Sr=6 
case 192+39: //Bpp=2 Sr=7 4BPP Stretch=8
case 192+40: //Bpp=2 Sr=8 
case 192+41: //Bpp=2 Sr=9 
case 192+42: //Bpp=2 Sr=10 
case 192+43: //Bpp=2 Sr=11 
case 192+44: //Bpp=2 Sr=12 
case 192+45: //Bpp=2 Sr=13 
case 192+46: //Bpp=2 Sr=14 
case 192+47: //Bpp=2 Sr=15 4BPP Stretch=16
case 192+48: //Bpp=3 Sr=0  Unsupported 
case 192+49: //Bpp=3 Sr=1 
case 192+50: //Bpp=3 Sr=2 
case 192+51: //Bpp=3 Sr=3 
case 192+52: //Bpp=3 Sr=4 
case 192+53: //Bpp=3 Sr=5 
case 192+54: //Bpp=3 Sr=6 
case 192+55: //Bpp=3 Sr=7 
case 192+56: //Bpp=3 Sr=8 
case 192+57: //Bpp=3 Sr=9 
case 192+58: //Bpp=3 Sr=10 
case 192+59: //Bpp=3 Sr=11 
case 192+60: //Bpp=3 Sr=12 
case 192+61: //Bpp=3 Sr=13 
case 192+62: //Bpp=3 Sr=14 
case 192+63: //Bpp=3 Sr=15 
	return;
	break;

			} //END SWITCH
	return;
}
// END of 16 Bit render loop *****************************************************************************************


// BEGIN of 24 Bit render loop *****************************************************************************************
void GimeGpu::UpdateScreen24(SystemState * /*USState24*/)
{
}
// END of 24 Bit render loop *****************************************************************************************



// BEGIN of 32 Bit render loop *****************************************************************************************

void GimeGpu::UpdateScreen32(SystemState* USState32)
{
	gGimeGpu.UpdateScreen32To(USState32->RamBuffer, USState32->PTRsurface32, USState32->LineCounter, USState32->SurfacePitch, USState32->ScanLines);
}

void GimeGpu::UpdateScreen32To(unsigned char *buffer, unsigned int *surface, int lineCounter, int surfacePitch, bool ScanLines)
{
	unsigned short HorzBeam = 0;
	//	unsigned int TextColor=0;
	unsigned char Pixel = 0;
	//	unsigned char StretchCount=0;
	//	unsigned char Mask=0,BitCount=0,Peek=0;
	unsigned char Character = 0, Attributes = 0;
	unsigned int TextPalette[2] = { 0,0 };
	unsigned short* WideBuffer = (unsigned short*)buffer;
	unsigned short WidePixel = 0;
	//	unsigned short lColor=0;
	//	unsigned short Yindex[4]={316,308,300,292};
	char Pix = 0, Bit = 0, Sphase = 0;
	char Carry1 = 0, Carry2 = 0;
	char Pcolor = 0;
	Surface32 szSurface32(surface);
	unsigned short y = lineCounter;
	long Xpitch = surfacePitch;
	Carry1 = 1;
	Pcolor = 0;
	
	if (curr_gmode != last_gmode) {
		std::string tmpout = "Graphics mode switched to " + std::string(curr_gmode) +"\n";
		OutputDebugString(tmpout.c_str());
		last_gmode = curr_gmode;
	}

#if USE_NEWTIMING
	// draw left side border:
	if ( (HorzCenter!=0) /* && (BoarderChange>0)*/)
#else
	if ((HorzCenter != 0) && (BoarderChange>0))
#endif
		for (unsigned short x=0;x<HorzCenter;x++)
		{
#if USE_NEWTIMING
			ProcessCpuLine(x & (~15));
#endif
			auto idx = x + (((y + VertCenter) * 2) * Xpitch);
			if (idx < 640 * 480) // wtf?
			{
				szSurface32[idx] = BoarderColor32;
				if (!ScanLines)
					szSurface32[idx + Xpitch] = BoarderColor32;
			}
#if USE_NEWTIMING
#else
			idx = x + (PixelsperLine * (Stretch + 1)) + HorzCenter + (((y + VertCenter) * 2) * Xpitch);
			if (idx < 640 * 480) // wtf?
			{
				szSurface32[idx] = BoarderColor32;
				if (!ScanLines)
					szSurface32[idx + Xpitch] = BoarderColor32;
			}
#endif
		}

	auto pmode4MonType = Pmode4MonType();

	if (LinesperRow < 13)
		TagY++;
	
	if (!y)
	{
		StartofVidram=NewStartofVidram;
		TagY=y;
	}

	auto rowLine = GetRowLine(y);
	auto Start = GetAddressStart(TagY);
	auto YStride = GetYStride(y, Xpitch);

	if (GimeXWideMode)
		RenderGimeXLine32(buffer, szSurface32, Start, YStride, Xpitch, ScanLines);
	else
	switch (MasterMode) // (GraphicsMode <<7) | (CompatMode<<6)  | ((Bpp & 3)<<4) | (Stretch & 15);
		{
			case 0: //Width 80
				curr_gmode = "80 Col. Text";
				Attributes=0;
				for (HorzBeam=0;HorzBeam<BytesperRow*ExtendedText;HorzBeam+=ExtendedText)
				{									
#if USE_NEWTIMING
					ProcessCpuLine(HorzCenter + HorzBeam / ExtendedText * 8);
#endif
					Character=buffer[Start+(unsigned char)(HorzBeam+Hoffset)];
					Pixel = GetFontRowCC3(Character, rowLine);
					int fg = 1;
					int bg = 0;
					if (ExtendedText==2)
					{
						Attributes=buffer[Start+(unsigned char)(HorzBeam+Hoffset)+1];
						fg = 8 + ((Attributes & 56) >> 3);
						bg = Attributes & 7;
						if  ((Attributes & 64) && rowLine == UnderlineRow)	//UnderLine
							Pixel=255;
						if ((!BlinkState) && !!(Attributes & 128))
							Pixel=0;
					}
					TextPalette[1]=Palette32Bit[fg];
					TextPalette[0]=Palette32Bit[bg];
					szSurface32[YStride+=1]=TextPalette[Pixel>>7];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>6)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>5)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>4)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>3)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>2)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>1)&1];
					szSurface32[YStride+=1]=TextPalette[Pixel&1];
					if (!ScanLines)
					{
						YStride-=8;
						YStride+=Xpitch;
						szSurface32[YStride+=1]=TextPalette[Pixel >>7 ];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>6)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>5)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>4)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>3)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>2)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>1)&1];
						szSurface32[YStride+=1]=TextPalette[Pixel&1];
						YStride-=Xpitch;
					}
				} 

			break;
			case 1:
			case 2: //Width 40
				curr_gmode = "40 Col. Text";
				Attributes=0;
				for (HorzBeam=0;HorzBeam<BytesperRow*ExtendedText;HorzBeam+=ExtendedText)
				{
#if USE_NEWTIMING
					ProcessCpuLine(HorzCenter + HorzBeam / ExtendedText * 16);
#endif
					Character=buffer[Start+(unsigned char)(HorzBeam+Hoffset)];
					Pixel = GetFontRowCC3(Character, rowLine);
					int fg = 1;
					int bg = 0;
					if (ExtendedText==2)
					{
						Attributes=buffer[Start+(unsigned char)(HorzBeam+Hoffset)+1];
						fg = 8 + ((Attributes & 56) >> 3);
						bg = Attributes & 7;
						if  ((Attributes & 64) && rowLine == UnderlineRow)	//UnderLine
							Pixel=255;
						if ((!BlinkState) && !!(Attributes & 128))
							Pixel=0;
					}
					TextPalette[1]=Palette32Bit[fg];
					TextPalette[0]=Palette32Bit[bg];
					szSurface32[YStride+=1]=TextPalette[Pixel>>7 ];
					szSurface32[YStride+=1]=TextPalette[Pixel>>7 ];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>6)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>6)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>5)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>5)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>4)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>4)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>3)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>3)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>2)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>2)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>1)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>1)&1];
					szSurface32[YStride+=1]=TextPalette[Pixel & 1];
					szSurface32[YStride+=1]=TextPalette[Pixel & 1];
					if (!ScanLines)
					{
						YStride-=16;
						YStride+=Xpitch;
						szSurface32[YStride+=1]=TextPalette[Pixel>>7 ];
						szSurface32[YStride+=1]=TextPalette[Pixel>>7 ];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>6)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>6)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>5)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>5)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>4)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>4)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>3)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>3)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>2)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>2)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>1)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>1)&1];
						szSurface32[YStride+=1]=TextPalette[Pixel & 1];
						szSurface32[YStride+=1]=TextPalette[Pixel & 1];
						YStride-=Xpitch;
					}
				} 
			break;
//			case 0:		//Hi Res text GraphicsMode=0 CompatMode=0 Ignore Bpp and Stretch

		//	case 2:
			case 3:
			case 4:
			case 5:
			case 6:
			case 7:
			case 8:
			case 9:
			case 10:
			case 11:
			case 12:
			case 13:
			case 14:
			case 15:
			case 16:		
			case 17:		
			case 18:
			case 19:
			case 20:
			case 21:
			case 22:
			case 23:
			case 24:
			case 25:
			case 26:
			case 27:
			case 28:
			case 29:
			case 30:
			case 31:
			case 32:		
			case 33:			
			case 34:
			case 35:
			case 36:
			case 37:
			case 38:
			case 39:
			case 40:
			case 41:
			case 42:
			case 43:
			case 44:
			case 45:
			case 46:
			case 47:
			case 48:
			case 49:
			case 50:
			case 51:
			case 52:
			case 53:
			case 54:
			case 55:
			case 56:
			case 57:
			case 58:
			case 59:
			case 60:
			case 61:
			case 62:
			case 63:
				break;
				for (HorzBeam=0;HorzBeam<BytesperRow*ExtendedText;HorzBeam+=ExtendedText)
				{									
					Character=buffer[Start+(unsigned char)(HorzBeam+Hoffset)];
					if (ExtendedText==2)
						Attributes=buffer[Start+(unsigned char)(HorzBeam+Hoffset)+1];
					else
						Attributes=0x18;
					Pixel=cc3Fontdata8x12[(Character & 127) * 8 + (y%8)]; 
					if  ( (Attributes & 64) && (y%8==7) )	//UnderLine
						Pixel=255;
					if ((!BlinkState) && !!(Attributes & 128))
						Pixel=0;				
					TextPalette[1]=Palette32Bit[8+((Attributes & 56)>>3)];
					TextPalette[0]=Palette32Bit[Attributes & 7];
					szSurface32[YStride+=1]=TextPalette[(Pixel & 128)/128 ];
					szSurface32[YStride+=1]=TextPalette[(Pixel & 64)/64];
					szSurface32[YStride+=1]=TextPalette[(Pixel & 32)/32 ];
					szSurface32[YStride+=1]=TextPalette[(Pixel & 16)/16];
					szSurface32[YStride+=1]=TextPalette[(Pixel & 8)/8 ];
					szSurface32[YStride+=1]=TextPalette[(Pixel & 4)/4];
					szSurface32[YStride+=1]=TextPalette[(Pixel & 2)/2 ];
					szSurface32[YStride+=1]=TextPalette[Pixel & 1];
				} 
			break;

//******************************************************************** Low Res Text
			case 64:		//Low Res text GraphicsMode=0 CompatMode=1 Ignore Bpp and Stretch
			case 65:
			case 66:
			case 67:
			case 68:
			case 69:
			case 70:
			case 71:
			case 72:
			case 73:
			case 74:
			case 75:
			case 76:
			case 77:
			case 78:
			case 79:
			case 80:		
			case 81:		
			case 82:
			case 83:
			case 84:
			case 85:
			case 86:
			case 87:
			case 88:
			case 89:
			case 90:
			case 91:
			case 92:
			case 93:
			case 94:
			case 95:
			case 96:		
			case 97:	
			case 98:
			case 99:
			case 100:
			case 101:
			case 102:
			case 103:
			case 104:
			case 105:
			case 106:
			case 107:
			case 108:
			case 109:
			case 110:
			case 111:
			case 112:		
			case 113:			
			case 114:
			case 115:
			case 116:
			case 117:
			case 118:
			case 119:
			case 120:
			case 121:
			case 122:
			case 123:
			case 124:
			case 125:
			case 126:
			case 127:
				curr_gmode = "32 Col. Text";
				for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam++)
				{										
#if USE_NEWTIMING
					ProcessCpuLine(HorzCenter + HorzBeam * 16);
#endif
					Character=buffer[Start+(unsigned char)(HorzBeam+Hoffset)];
					switch ((Character & 192) >> 6)
					{
					case 0:
						Character = Character & 63;
						TextPalette[0]=Palette32Bit[TextBGPalette];
						TextPalette[1]=Palette32Bit[TextFGPalette];
						if (LowerCase && (Character < 32))
							Pixel=ntsc_round_fontdata8x12[(Character + 80)*12+ TextFontLine(y)];
						else
							Pixel=~ntsc_round_fontdata8x12[Character *12+ TextFontLine(y)];
					break;

					case 1:
						Character = Character & 63;
						TextPalette[0]=Palette32Bit[TextBGPalette];
						TextPalette[1]=Palette32Bit[TextFGPalette];
						Pixel=ntsc_round_fontdata8x12[Character*12+ TextFontLine(y)];
					break;

					case 2:
					case 3:
						TextPalette[1] = Palette32Bit[(Character & 112) >> 4];
						TextPalette[0] = Palette32Bit[8];
						Character = 64 + (Character & 0xF);
						Pixel=ntsc_round_fontdata8x12[Character*12+ (y%12)];
					break;

					} //END SWITCH
					szSurface32[YStride+=1]=TextPalette[Pixel>>7];
					szSurface32[YStride+=1]=TextPalette[Pixel>>7];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>6)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>6)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>5)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>5)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>4)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>4)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>3)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>3)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>2)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>2)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>1)&1];
					szSurface32[YStride+=1]=TextPalette[(Pixel>>1)&1];
					szSurface32[YStride+=1]=TextPalette[Pixel & 1];
					szSurface32[YStride+=1]=TextPalette[Pixel & 1];
					if (!ScanLines)
					{
						YStride-=16;
						YStride+=Xpitch;
						szSurface32[YStride+=1]=TextPalette[Pixel>>7];
						szSurface32[YStride+=1]=TextPalette[Pixel>>7];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>6)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>6)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>5)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>5)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>4)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>4)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>3)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>3)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>2)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>2)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>1)&1];
						szSurface32[YStride+=1]=TextPalette[(Pixel>>1)&1];
						szSurface32[YStride+=1]=TextPalette[Pixel & 1];
						szSurface32[YStride+=1]=TextPalette[Pixel & 1];
						YStride-=Xpitch;
					}
				
				} // Next HorzBeam

			break;
case 128+0: //Bpp=0 Sr=0 1BPP Stretch=1
	curr_gmode = "HSCREEN 3";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=1
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 8);
#endif
		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		if (!ScanLines)
		{
			YStride-=16;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
			YStride-=Xpitch;
	}
}
break;
//case 192+1:
case 128+1: //Bpp=0 Sr=1 1BPP Stretch=2
case 128+2:	//Bpp=0 Sr=2 
	curr_gmode = "gmode5";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=2
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 16);
#endif
		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];

		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];

		if (!ScanLines)
		{
			YStride -= 16;
			YStride += Xpitch;
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 7)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 7)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 6)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 6)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 5)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 5)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 4)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 4)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 3)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 3)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 2)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 2)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 1)];
			szSurface32[YStride += 1] = Palette32Bit[1 & (WidePixel >> 1)];
			szSurface32[YStride += 1] = Palette32Bit[1 & WidePixel];
			szSurface32[YStride += 1] = Palette32Bit[1 & WidePixel];
			YStride -= Xpitch;
		}

#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + (HorzBeam + 1) * 16);
#endif
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];

		if (!ScanLines)
		{
			YStride -= 16;
			YStride += Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
			YStride-=Xpitch;
	}
}
	break;

case 128+3: //Bpp=0 Sr=3 1BPP Stretch=4
case 128+4: //Bpp=0 Sr=4
case 128+5: //Bpp=0 Sr=5
case 128+6: //Bpp=0 Sr=6
	curr_gmode = "gmode6";
for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=4
{
#if USE_NEWTIMING
	ProcessCpuLine(HorzCenter + HorzBeam * 32);
#endif
	WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];

	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];

	if (!ScanLines)
	{
		YStride-=64;
		YStride+=Xpitch;
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		YStride-=Xpitch;
	}
}
break;
case 128+7: //Bpp=0 Sr=7 1BPP Stretch=8 
case 128+8: //Bpp=0 Sr=8
case 128+9: //Bpp=0 Sr=9
case 128+10: //Bpp=0 Sr=10
case 128+11: //Bpp=0 Sr=11
case 128+12: //Bpp=0 Sr=12
case 128+13: //Bpp=0 Sr=13
case 128+14: //Bpp=0 Sr=14
	curr_gmode = "gmode7";
for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=8
{
#if USE_NEWTIMING
	ProcessCpuLine(HorzCenter + HorzBeam * 64);
#endif
	WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
	szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];

	if (!ScanLines)
	{
		YStride-=128;
		YStride+=Xpitch;
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>7)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>5)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>3)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>1)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>15)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>13)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>11)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>9)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 1 & (WidePixel>>8)];
		YStride-=Xpitch;
	}
}
break;

case 128+15: // 2 colours, 128 or 160 bytes: no dot rate this fast, see SetupDisplay
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2)
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 4);
#endif
		const unsigned int color=Palette32Bit[buffer[VidMask & (Start+(unsigned char)(Hoffset+HorzBeam))]>>7];
		for (int dot=0;dot<8;dot++)
		{
			szSurface32[YStride+=1]=color;
			if (!ScanLines)
				szSurface32[YStride+Xpitch]=color;
		}
	}
break;
case 128+16: //BPP=1 Sr=0  2BPP Stretch=1
	curr_gmode = "gmode8";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=1
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 4);
#endif
		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		if (!ScanLines)
		{
			YStride-=8;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			YStride-=Xpitch;
		}
	}
break;

case 128+17: //Bpp=1 Sr=1  2BPP Stretch=2
case 128+18: //Bpp=1 Sr=2
	curr_gmode = "HSCREEN 1";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=2
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 8);
#endif
		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];

		if (!ScanLines)
		{
			YStride-=16;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			YStride-=Xpitch;
		}
	}
break;

case 128+19: //Bpp=1 Sr=3  2BPP Stretch=4
case 128+20: //Bpp=1 Sr=4
case 128+21: //Bpp=1 Sr=5
case 128+22: //Bpp=1 Sr=6
	curr_gmode = "gmode10";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=4
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 16);
#endif
		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];

		if (!ScanLines)
		{
			YStride-=32;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			YStride-=Xpitch;
		}
	}
break;

case 128+23: //Bpp=1 Sr=7  2BPP Stretch=8
case 128+24: //Bpp=1 Sr=8
case 128+25: //Bpp=1 Sr=9 
case 128+26: //Bpp=1 Sr=10 
case 128+27: //Bpp=1 Sr=11 
case 128+28: //Bpp=1 Sr=12 
case 128+29: //Bpp=1 Sr=13 
case 128+30: //Bpp=1 Sr=14
	curr_gmode = "gmode11";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=8
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 32);
#endif
		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];

		if (!ScanLines)
		{
			YStride-=64;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			YStride-=Xpitch;
		}
	}
break;
	
case 128+31: //Bpp=1 Sr=15 2BPP Stretch=16 
	curr_gmode = "gmode12";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=16
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 64);
#endif

		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];

		if (!ScanLines)
		{
			YStride-=128;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>6)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>2)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>14)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>10)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 3 & (WidePixel>>8)];
			YStride-=Xpitch;
		}
	}
break;

case 128+32: //Bpp=2 Sr=0 4BPP Stretch=1
	curr_gmode = "gmode13";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=1
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 2);
#endif

		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		if (!ScanLines)
		{
			YStride-=4;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			YStride-=Xpitch;
		}
	}
break;

case 128+33: //Bpp=2 Sr=1 4BPP Stretch=2 
case 128+34: //Bpp=2 Sr=2
	curr_gmode = "HSCREEN 2";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=2
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 4);
#endif

		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		if (!ScanLines)
		{
			YStride -= 4;
			YStride += Xpitch;
			szSurface32[YStride += 1] = Palette32Bit[15 & (WidePixel >> 4)];
			szSurface32[YStride += 1] = Palette32Bit[15 & (WidePixel >> 4)];
			szSurface32[YStride += 1] = Palette32Bit[15 & WidePixel];
			szSurface32[YStride += 1] = Palette32Bit[15 & WidePixel];
			YStride -= Xpitch;
		}

#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + (HorzBeam+1) * 4);
#endif
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		if (!ScanLines)
		{
			YStride -= 4;
			YStride += Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			YStride-=Xpitch;
		}
	}
break;

case 128+35: //Bpp=2 Sr=3 4BPP Stretch=4
case 128+36: //Bpp=2 Sr=4 
case 128+37: //Bpp=2 Sr=5 
case 128+38: //Bpp=2 Sr=6 
	curr_gmode = "gmode15";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=4
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 8);
#endif

		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];

		if (!ScanLines)
		{
			YStride-=16;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			YStride-=Xpitch;
		}
	}
break;

case 128+39: //Bpp=2 Sr=7 4BPP Stretch=8
case 128+40: //Bpp=2 Sr=8 
case 128+41: //Bpp=2 Sr=9 
case 128+42: //Bpp=2 Sr=10 
case 128+43: //Bpp=2 Sr=11 
case 128+44: //Bpp=2 Sr=12 
case 128+45: //Bpp=2 Sr=13 
case 128+46: //Bpp=2 Sr=14
	curr_gmode = "gmode16";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=8
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 16);
#endif

		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];

		if (!ScanLines)
		{
			YStride-=32;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			YStride-=Xpitch;
		}
	}
break;

case 128+47: //Bpp=2 Sr=15 4BPP Stretch=16
	curr_gmode = "gmode17";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //4bbp Stretch=16
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 32);
#endif

		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
		szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];

		if (!ScanLines)
		{
			YStride-=64;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>4)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & WidePixel];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>12)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			szSurface32[YStride+=1]=Palette32Bit[ 15 & (WidePixel>>8)];
			YStride-=Xpitch;
		}
	}
break;	
case 128+48: //Bpp=3 Sr=0  Unsupported 
case 128+49: //Bpp=3 Sr=1 
case 128+50: //Bpp=3 Sr=2 
case 128+51: //Bpp=3 Sr=3 
case 128+52: //Bpp=3 Sr=4 
case 128+53: //Bpp=3 Sr=5 
case 128+54: //Bpp=3 Sr=6 
case 128+55: //Bpp=3 Sr=7 
case 128+56: //Bpp=3 Sr=8 
case 128+57: //Bpp=3 Sr=9 
case 128+58: //Bpp=3 Sr=10 
case 128+59: //Bpp=3 Sr=11 
case 128+60: //Bpp=3 Sr=12 
case 128+61: //Bpp=3 Sr=13 
case 128+62: //Bpp=3 Sr=14 
case 128+63: //Bpp=3 Sr=15 

	break;
//	XXXXXXXXXXXXXXXXXXXXXX;
case 192+0: //Bpp=0 Sr=0 1BPP Stretch=1
	curr_gmode = "gmode18";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=1
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 8);
#endif

		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		if (!ScanLines)
		{
			YStride-=16;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
			YStride-=Xpitch;
	}
}
break;

case 192+1: //Bpp=0 Sr=1 1BPP Stretch=2
case 192+2:	//Bpp=0 Sr=2 
	curr_gmode = "gmode19 (PMODE4)";

	if (!pmode4MonType && GetPaletteType() == PALETTE_NTSC)
	{
		// byte pointer to ram
		const unsigned char* cocoRam = (unsigned char*)WideBuffer;
		// destination screen (less 2 pixels for bleed)
		size_t surfaceDest = (((y + VertCenter) * 2) * Xpitch) + HorzCenter;
		// source coco screens
		const unsigned char* cocoSrc = cocoRam + (VidMask & (Start + (unsigned char)Hoffset));
		RenderPMODE4NTSC(szSurface32, surfaceDest, Xpitch, cocoSrc, ScanLines);
	}
	else
	{
		for (HorzBeam = 0; HorzBeam < BytesperRow; HorzBeam += 2) //1bbp Stretch=2
		{
#if USE_NEWTIMING
			ProcessCpuLine(HorzCenter + HorzBeam * 16);
#endif
			WidePixel = WideBuffer[(VidMask & (Start + (unsigned char)(Hoffset + HorzBeam))) >> 1];
			//************************************************************************************
#if !USE_NEWTIMING
			if (!pmode4MonType && BoarderColor32 == 0xFFFFFF)
			{ //Pcolor
				for (Bit = 7; Bit >= 0; Bit--)
				{
					Pix = (1 & (WidePixel >> Bit));
					Sphase = (Carry2 << 2) | (Carry1 << 1) | Pix;
					switch (Sphase)
					{
					case 0:
					case 4:
					case 6:
						Pcolor = 0;
						break;
					case 1:
					case 5:
						Pcolor = (Bit & 1) + 1;
						break;
					case 2:
						//	Pcolor=(!(Bit &1))+1; Use last color
						break;
					case 3:
						Pcolor = 3;
						if ((int)YStride > 0)
						{
							szSurface32[YStride - 1] = Afacts32[ColorInvert][3];
							if (!ScanLines)
								szSurface32[YStride + Xpitch - 1] = Afacts32[ColorInvert][3];
							szSurface32[YStride] = Afacts32[ColorInvert][3];
							if (!ScanLines)
								szSurface32[YStride + Xpitch] = Afacts32[ColorInvert][3];
						}
						break;
					case 7:
						Pcolor = 3;
						break;
					} //END Switch

					szSurface32[YStride += 1] = Afacts32[ColorInvert][Pcolor];
					if (!ScanLines)
						szSurface32[YStride + Xpitch] = Afacts32[ColorInvert][Pcolor];
					szSurface32[YStride += 1] = Afacts32[ColorInvert][Pcolor];
					if (!ScanLines)
						szSurface32[YStride + Xpitch] = Afacts32[ColorInvert][Pcolor];
					Carry2 = Carry1;
					Carry1 = Pix;
				}

				for (Bit = 15; Bit >= 8; Bit--)
				{
					Pix = (1 & (WidePixel >> Bit));
					Sphase = (Carry2 << 2) | (Carry1 << 1) | Pix;
					switch (Sphase)
					{
					case 0:
					case 4:
					case 6:
						Pcolor = 0;
						break;
					case 1:
					case 5:
						Pcolor = (Bit & 1) + 1;
						break;
					case 2:
						//	Pcolor=(!(Bit &1))+1; Use last color
						break;
					case 3:
						Pcolor = 3;
						szSurface32[YStride - 1] = Afacts32[ColorInvert][3];
						if (!ScanLines)
							szSurface32[YStride + Xpitch - 1] = Afacts32[ColorInvert][3];
						szSurface32[YStride] = Afacts32[ColorInvert][3];
						if (!ScanLines)
							szSurface32[YStride + Xpitch] = Afacts32[ColorInvert][3];
						break;
					case 7:
						Pcolor = 3;
						break;
					} //END Switch

					szSurface32[YStride += 1] = Afacts32[ColorInvert][Pcolor];
					if (!ScanLines)
						szSurface32[YStride + Xpitch] = Afacts32[ColorInvert][Pcolor];
					szSurface32[YStride += 1] = Afacts32[ColorInvert][Pcolor];
					if (!ScanLines)
						szSurface32[YStride + Xpitch] = Afacts32[ColorInvert][Pcolor];
					Carry2 = Carry1;
					Carry1 = Pix;
				}

			}
			else
#endif
			{
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 7))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 7))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 6))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 6))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 5))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 5))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 4))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 4))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 3))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 3))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 2))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 2))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 1))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 1))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & WidePixel)];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & WidePixel)];
				if (!ScanLines)
				{
					YStride -= 16;
					YStride += Xpitch;
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 7))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 7))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 6))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 6))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 5))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 5))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 4))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 4))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 3))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 3))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 2))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 2))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 1))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 1))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & WidePixel)];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & WidePixel)];
					YStride -= Xpitch;
				}

#if USE_NEWTIMING
				ProcessCpuLine(HorzCenter + (HorzBeam + 1) * 16);
#endif

				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 15))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 15))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 14))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 14))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 13))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 13))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 12))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 12))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 11))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 11))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 10))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 10))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 9))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 9))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 8))];
				szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 8))];
				if (!ScanLines)
				{
					YStride -= 16;
					YStride += Xpitch;
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 15))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 15))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 14))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 14))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 13))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 13))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 12))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 12))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 11))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 11))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 10))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 10))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 9))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 9))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 8))];
					szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 8))];
					YStride -= Xpitch;
				}
			}

		}
	}
	
	break;

case 192+3: //Bpp=0 Sr=3 1BPP Stretch=4 PMODE 0
case 192+4: //Bpp=0 Sr=4
case 192+5: //Bpp=0 Sr=5
case 192+6: //Bpp=0 Sr=6
	curr_gmode = "gmode20 (PMODE0 / PMODE2)";
for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=4
{
#if USE_NEWTIMING
	ProcessCpuLine(HorzCenter + HorzBeam * 32);
#endif
	WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];

	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	
	if (!ScanLines)
	{
		YStride -= 16;
		YStride += Xpitch;
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 7))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 7))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 7))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 7))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 6))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 6))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 6))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 6))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 5))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 5))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 5))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 5))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 4))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 4))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 4))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 4))];
		YStride -= Xpitch;
	}

#if USE_NEWTIMING
	ProcessCpuLine(HorzCenter + HorzBeam * 32 + 16);
#endif

	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];

	if (!ScanLines)
	{
		YStride -= 16;
		YStride += Xpitch;
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 3))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 3))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 3))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 3))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 2))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 2))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 2))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 2))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 1))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 1))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 1))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 1))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & WidePixel)];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & WidePixel)];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & WidePixel)];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & WidePixel)];
		YStride -= Xpitch;
	}
#if USE_NEWTIMING
	ProcessCpuLine(HorzCenter + HorzBeam * 32 + 32);
#endif
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];

	if (!ScanLines)
	{
		YStride -= 16;
		YStride += Xpitch;
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 15))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 15))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 15))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 15))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 14))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 14))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 14))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 14))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 13))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 13))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 13))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 13))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 12))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 12))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 12))];
		szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (1 & (WidePixel >> 12))];
		YStride -= Xpitch;
	}

#if USE_NEWTIMING
	ProcessCpuLine(HorzCenter + HorzBeam * 32 + 48);
#endif

	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];

	if (!ScanLines)
	{
		YStride -= 16;
		YStride += Xpitch;
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		YStride-=Xpitch;
	}
}
break;
case 192+7: //Bpp=0 Sr=7 1BPP Stretch=8 
case 192+8: //Bpp=0 Sr=8
case 192+9: //Bpp=0 Sr=9
case 192+10: //Bpp=0 Sr=10
case 192+11: //Bpp=0 Sr=11
case 192+12: //Bpp=0 Sr=12
case 192+13: //Bpp=0 Sr=13
case 192+14: //Bpp=0 Sr=14
	curr_gmode = "gmode21";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //1bbp Stretch=8
{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 64);
#endif
	WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
	szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];

	if (!ScanLines)
	{
		YStride-=128;
		YStride+=Xpitch;
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>7))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>5))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>3))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>1))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>15))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>13))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>11))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>9))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 1 & (WidePixel>>8))];
		YStride-=Xpitch;
	}
}
break;

case 192+15: //Bpp=0 Sr=15 1BPP Stretch=16
case 192+16: //BPP=1 Sr=0  2BPP Stretch=1
	curr_gmode = "gmode22";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=1
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 4);
#endif
		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		if (!ScanLines)
		{
			YStride-=8;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=Xpitch;
		}
	}
break;

case 192+17: //Bpp=1 Sr=1  2BPP Stretch=2
case 192+18: //Bpp=1 Sr=2
	curr_gmode = "gmode23";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=2
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 8);
#endif
		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!ScanLines)
		{
			YStride-=16;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=Xpitch;
		}
	}
break;

case 192+19: //Bpp=1 Sr=3  2BPP Stretch=4
case 192+20: //Bpp=1 Sr=4
case 192+21: //Bpp=1 Sr=5
case 192+22: //Bpp=1 Sr=6
	curr_gmode = "gmode24 (PMODE1 / PMODE3)";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=4
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 16);
#endif
		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];

		if (!ScanLines)
		{
			YStride -= 16;
			YStride += Xpitch;
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 6))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 6))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 6))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 6))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 4))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 4))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 4))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 4))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 2))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 2))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 2))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & (WidePixel >> 2))];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & WidePixel)];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & WidePixel)];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & WidePixel)];
			szSurface32[YStride += 1] = Palette32Bit[PaletteIndex + (3 & WidePixel)];
			YStride -= Xpitch;
		}

#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + (HorzBeam + 1) * 16);
#endif

		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!ScanLines)
		{
			YStride -= 16;
			YStride += Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=Xpitch;
		}
	}
break;

case 192+23: //Bpp=1 Sr=7  2BPP Stretch=8
case 192+24: //Bpp=1 Sr=8
case 192+25: //Bpp=1 Sr=9 
case 192+26: //Bpp=1 Sr=10 
case 192+27: //Bpp=1 Sr=11 
case 192+28: //Bpp=1 Sr=12 
case 192+29: //Bpp=1 Sr=13 
case 192+30: //Bpp=1 Sr=14
	curr_gmode = "gmode25";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=8
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 32);
#endif
		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!ScanLines)
		{
			YStride-=64;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=Xpitch;
		}
	}
break;
	
case 192+31: //Bpp=1 Sr=15 2BPP Stretch=16 
	curr_gmode = "gmode26";
	for (HorzBeam=0;HorzBeam<BytesperRow;HorzBeam+=2) //2bbp Stretch=16
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 64);
#endif
		WidePixel=WideBuffer[(VidMask & ( Start+(unsigned char)(Hoffset+HorzBeam) ))>>1];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
		szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];

		if (!ScanLines)
		{
			YStride-=128;
			YStride+=Xpitch;
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>6))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>4))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>2))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & WidePixel)];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>14))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>12))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>10))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			szSurface32[YStride+=1]=Palette32Bit[PaletteIndex+( 3 & (WidePixel>>8))];
			YStride-=Xpitch;
		}
	}
break;

case 192+32: //Bpp=2 Sr=0 4BPP Stretch=1 Unsupport with Compat set
case 192+33: //Bpp=2 Sr=1 4BPP Stretch=2 
case 192+34: //Bpp=2 Sr=2
case 192+35: //Bpp=2 Sr=3 4BPP Stretch=4
case 192+36: //Bpp=2 Sr=4 
case 192+37: //Bpp=2 Sr=5 
case 192+38: //Bpp=2 Sr=6 
case 192+39: //Bpp=2 Sr=7 4BPP Stretch=8
case 192+40: //Bpp=2 Sr=8 
case 192+41: //Bpp=2 Sr=9 
case 192+42: //Bpp=2 Sr=10 
case 192+43: //Bpp=2 Sr=11 
case 192+44: //Bpp=2 Sr=12 
case 192+45: //Bpp=2 Sr=13 
case 192+46: //Bpp=2 Sr=14 
case 192+47: //Bpp=2 Sr=15 4BPP Stretch=16
case 192+48: //Bpp=3 Sr=0  Unsupported 
case 192+49: //Bpp=3 Sr=1 
case 192+50: //Bpp=3 Sr=2 
case 192+51: //Bpp=3 Sr=3 
case 192+52: //Bpp=3 Sr=4 
case 192+53: //Bpp=3 Sr=5 
case 192+54: //Bpp=3 Sr=6 
case 192+55: //Bpp=3 Sr=7 
case 192+56: //Bpp=3 Sr=8 
case 192+57: //Bpp=3 Sr=9 
case 192+58: //Bpp=3 Sr=10 
case 192+59: //Bpp=3 Sr=11 
case 192+60: //Bpp=3 Sr=12 
case 192+61: //Bpp=3 Sr=13 
case 192+62: //Bpp=3 Sr=14 
case 192+63: //Bpp=3 Sr=15 
	break;

} //END SWITCH

#if USE_NEWTIMING

	// draw right side border:
	if ((HorzCenter != 0) /* && (BoarderChange>0)*/)
	{
		for (unsigned short x = 0;x < HorzCenter;x++)
		{
			auto px = x + (PixelsperLine * (Stretch + 1)) + HorzCenter;
			auto idx = px + (((y + VertCenter) * 2) * Xpitch);
			ProcessCpuLine(x + (PixelsperLine * (Stretch + 1)) + HorzCenter);
			if (idx < 640 * 480) // wtf?
			{
				szSurface32[idx] = BoarderColor32;
				if (!ScanLines)
					szSurface32[idx + Xpitch] = BoarderColor32;
			}
		}
	}
#endif
}
// END of 32 Bit render loop *****************************************************************************************

void GimeGpu::DrawTopBoarder8(SystemState *DTState)
{
	unsigned short x;
#if !USE_NEWTIMING
	if (BoarderChange==0)
		return;
#endif

	for (x=0;x<DTState->WindowSize.w;x++)
	{
		DTState->PTRsurface8[x +((DTState->LineCounter*2)*DTState->SurfacePitch)]=BoarderColor8|128;
		if (!DTState->ScanLines)
			DTState->PTRsurface8[x +((DTState->LineCounter*2+1)*DTState->SurfacePitch)]=BoarderColor8|128;
	}
}

void GimeGpu::DrawTopBoarder16(SystemState *DTState)
{
	unsigned short x;
#if !USE_NEWTIMING
	if (BoarderChange==0)
		return;
#endif

	for (x=0;x<DTState->WindowSize.w;x++)
	{
		DTState->PTRsurface16[x +((DTState->LineCounter*2)*DTState->SurfacePitch)]=BoarderColor16;
		if (!DTState->ScanLines)
			DTState->PTRsurface16[x +((DTState->LineCounter*2+1)*DTState->SurfacePitch)]=BoarderColor16;
	}
}

void GimeGpu::DrawTopBoarder24(SystemState * /*DTState*/)
{
}

void GimeGpu::DrawTopBoarder32(SystemState *DTState)
{
	unsigned short x;
#if !USE_NEWTIMING
	if (BoarderChange==0)
		return;
#endif

	for (x=0;x<DTState->WindowSize.w;x++)
	{
#if USE_NEWTIMING
		ProcessCpuLine(x & (~15));
#endif
		DTState->PTRsurface32[x +((DTState->LineCounter*2)*DTState->SurfacePitch)]=BoarderColor32;
		if (!DTState->ScanLines)
			DTState->PTRsurface32[x +((DTState->LineCounter*2+1)*DTState->SurfacePitch)]=BoarderColor32;
	}
}

//  Occasionaly the LinesPerScreen and VertCenter values are wrong when
//  the DrawBottomBorder routines are called.  This sometimes causes an
//  access violation crash which seems to happen most often while booting
//  NitrOS9. As a stop gap the surface index calculated from these values
//  is checked before being used to draw the lines at the border.

void GimeGpu::DrawBottomBoarder8(SystemState *DTState)
{
#if !USE_NEWTIMING
	if (BoarderChange==0) return;
#endif
	int ndx = 2 * (LinesperScreen + VertCenter + DTState->LineCounter);
	if (ndx >= DTState->WindowSize.h) return;  // Range check
	unsigned int cnt = DTState->WindowSize.w;
	if (!DTState->ScanLines) cnt *= 2;
	unsigned char *p = DTState->PTRsurface8 + DTState->SurfacePitch * ndx;
	while(cnt--) *p++ = BoarderColor8|128;
}

void GimeGpu::DrawBottomBoarder16(SystemState *DTState)
{
#if !USE_NEWTIMING
	if (BoarderChange==0) return;
#endif
	int ndx = 2 * (LinesperScreen + VertCenter + DTState->LineCounter);
	if (ndx >= DTState->WindowSize.h) return;  // Range check
	unsigned int cnt = DTState->WindowSize.w;
	if (!DTState->ScanLines) cnt *= 2;
	unsigned short *p = DTState->PTRsurface16 + DTState->SurfacePitch * ndx;
	while(cnt--) *p++ = BoarderColor16;
}

void GimeGpu::DrawBottomBoarder24(SystemState * /*DTState*/)
{
}

void GimeGpu::DrawBottomBoarder32(SystemState *DTState)
{
#if !USE_NEWTIMING
	if (BoarderChange==0) return;
#endif
	int ndx = 2 * (LinesperScreen + VertCenter + DTState->LineCounter);
	if (ndx >= DTState->WindowSize.h) return;  // Range check
	unsigned int cnt = DTState->WindowSize.w;
	//if (!DTState->ScanLines) cnt *= 2;
	unsigned int *p = DTState->PTRsurface32 + DTState->SurfacePitch * ndx;
	int x = 0;
	while (cnt--)
	{
#if USE_NEWTIMING
		ProcessCpuLine(x & (~15));
#endif

		*p = BoarderColor32;
		if (!DTState->ScanLines)
			*(p + DTState->SurfacePitch) = BoarderColor32;
		++p;
		++x;
	}
}

void GimeGpu::TogBlinkState()
{
	BlinkState = BlinkState ^ 1;
}

// These grab the Video info for all COCO 2 modes
void GimeGpu::SetGimeVdgOffset(unsigned char Offset)
{
	if ( CC2Offset != Offset)
	{
		CC2Offset=Offset;
		SetupDisplay();
	}
}

void GimeGpu::SetGimeVdgMode(unsigned char VdgMode) //3 bits from SAM Registers
{
	if (CC2VDGMode != VdgMode)
	{
		CC2VDGMode=VdgMode;
		SetupDisplay();
#if !USE_NEWTIMING
		BoarderChange=3;
#endif
	}
}

void GimeGpu::SetGimeVdgMode2(unsigned char Vdgmode2) //5 bits from PIA Register
{
#if USE_NEWTIMING
	auto changed = CC2VDGPiaMode ^ Vdgmode2;
	CC2VDGPiaMode = Vdgmode2;

	if (changed == 1)
	{
		if (mImmediate)
		{
			SetupColorSet(Vdgmode2 & 1);
		}
		else PushLineUpdate([=]() 
		{ 
			SetupColorSet(Vdgmode2 & 1); 
		});
	}
	else if (changed) // other changes
	{
		if (mImmediate)
		{
			SetupDisplay();
		}
		else PushLineUpdate([=]()
		{
			SetupDisplay();
		});
	}
#else
	if (CC2VDGPiaMode != Vdgmode2)
	{
		CC2VDGPiaMode = Vdgmode2;
		SetupDisplay();
		BoarderChange = 3;
	}
#endif
}

//These grab the Video info for all COCO 3 modes

void GimeGpu::SetVerticalOffsetRegister(unsigned short Register)
{
	if (VerticalOffsetRegister != Register)
	{
		VerticalOffsetRegister=Register;

		SetupDisplay();
	}
}

void GimeGpu::SetVerticalScroll(unsigned char scroll)
{
	static const unsigned int vsc[8][16] = 
	{ 
		{ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, // 1
		{ 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, // 1
		{ 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, // 2
		{ 0, 1, 2, 3, 4, 5, 6, 7, 0, 0, 0, 0, 0, 0, 0, 0 }, // 8
		{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 0, 8, 0, 8, 0, 8, 0 }, // 9
		{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 0, 8, 9, 0, 0 }, // 10
		{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 0, 8, 9, 10, 0 }, // 11
		{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 }, // 16
	};
	VertScroll = vsc[CC3Vmode & 7][scroll & 0xF];
}

void GimeGpu::SetCompatMode(unsigned char Register)
{
	if (CompatMode != Register)
	{
		CompatMode=Register;
		SetupDisplay();
#if !USE_NEWTIMING
		BoarderChange=3;
#endif
	}
}

void GimeGpu::SetGimePalette(unsigned char palette,unsigned char color) 
{
#if USE_NEWTIMING
	if (mImmediate)
	{
		Palette[palette] = color & 63;
		UpdatePaletteEntry(palette);
	}
	else PushLineUpdate([=]()
	{
		Palette[palette] = color & 63;
		UpdatePaletteEntry(palette);
	});

#else
	// Convert the 6bit rgbrgb value to rrrrrggggggbbbbb for the Real video hardware.
	//	unsigned char r,g,b;
	Palette[palette]=color &63;
	Palette8Bit[palette]=PaletteLookup8[MonType][color & 63]; 
	Palette16Bit[palette]=PaletteLookup16[MonType][color & 63];
	Palette32Bit[palette]=PaletteLookup32[MonType][color & 63];
#endif
}

bool GimeGpu::CopyPalette(const GimeGpu& other)
{
	auto cmp = memcmp(Palette, other.Palette, sizeof(Palette));
	memcpy(Palette, other.Palette, sizeof(Palette));
	memcpy(Palette8Bit, other.Palette8Bit, sizeof(Palette8Bit));
	memcpy(Palette16Bit, other.Palette16Bit, sizeof(Palette16Bit));
	memcpy(Palette32Bit, other.Palette32Bit, sizeof(Palette32Bit));
	memcpy(PaletteExt, other.PaletteExt, sizeof(PaletteExt));
	memcpy(Palette256, other.Palette256, sizeof(Palette256));
	memcpy(Palette256_32Bit, other.Palette256_32Bit, sizeof(Palette256_32Bit));
	return cmp != 0;
}

//
// GIME-X 9 bit colour. The normal 6 bit palette value supplies the upper two bits
// of each channel (R1G1B1R0G0B0 -> bits 2 and 1) and the GIME-X extension supplies
// the LSB. Intensities are chosen so an extension of 0 matches the standard RGB table.
// TODO: compare intensities against real GIME-X VGA/RGB output.
//
// Linear 3 bit DAC levels (255*n/7), measured from a GIME-X VGA capture of
// the default 256 colour palette. Default blue has no LSB so it tops out at 219.
static const unsigned char GimeXIntensity[8] = { 0,36,73,109,146,182,219,255 };

static unsigned short ToColor9(unsigned char c6, unsigned char ext)
{
	unsigned r = ((c6 >> 5) & 1) << 2 | ((c6 >> 2) & 1) << 1 | ((ext >> 2) & 1);
	unsigned g = ((c6 >> 4) & 1) << 2 | ((c6 >> 1) & 1) << 1 | ((ext >> 1) & 1);
	unsigned b = ((c6 >> 3) & 1) << 2 | ((c6 >> 0) & 1) << 1 | ((ext >> 0) & 1);
	return (unsigned short)((r << 6) | (g << 3) | b);
}

static unsigned int Color9To32(unsigned short c9)
{
	return (GimeXIntensity[(c9 >> 6) & 7] << 16) | (GimeXIntensity[(c9 >> 3) & 7] << 8) | GimeXIntensity[c9 & 7];
}

unsigned int GimeGpu::PaletteColor32(unsigned char color6, unsigned char ext) const
{
	// composite and plain GIME use the existing lookup tables
	if (ext == 0 || MonType == 0)
		return PaletteLookup32[MonType][color6 & 63];
	return Color9To32(ToColor9(color6, ext));
}

void GimeGpu::UpdatePaletteEntry(unsigned char palette)
{
	auto color = Palette[palette] & 63;
	Palette8Bit[palette] = PaletteLookup8[MonType][color];
	Palette16Bit[palette] = PaletteLookup16[MonType][color];
	Palette32Bit[palette] = PaletteColor32(color, PaletteExt[palette]);
}

void GimeGpu::SetGimePaletteExt(unsigned char palette, unsigned char ext)
{
	auto apply = [=]()
	{
		PaletteExt[palette] = ext & 7;
		UpdatePaletteEntry(palette);
	};
#if USE_NEWTIMING
	if (mImmediate) apply();
	else PushLineUpdate(apply);
#else
	apply();
#endif
}

// $FFE0: copy palette 0 (9 bits) into the 256 colour palette at index
void GimeGpu::SetPalette256FromPalette0(unsigned char index)
{
	auto apply = [=]()
	{
		Palette256[index] = ToColor9(Palette[0], PaletteExt[0]);
		Palette256_32Bit[index] = Color9To32(Palette256[index]);
	};
#if USE_NEWTIMING
	if (mImmediate) apply();
	else PushLineUpdate(apply);
#else
	apply();
#endif
}

// default 256 colour palette: index bits 7..0 = R2 G2 B2 R1 G1 B1 R0 G0
void GimeGpu::ResetPalette256()
{
	for (unsigned n = 0; n < 256; ++n)
	{
		unsigned r = ((n >> 7) & 1) << 2 | ((n >> 4) & 1) << 1 | ((n >> 1) & 1);
		unsigned g = ((n >> 6) & 1) << 2 | ((n >> 3) & 1) << 1 | ((n >> 0) & 1);
		unsigned b = ((n >> 5) & 1) << 2 | ((n >> 2) & 1) << 1;
		Palette256[n] = (unsigned short)((r << 6) | (g << 3) | b);
		Palette256_32Bit[n] = Color9To32(Palette256[n]);
	}
	memset(PaletteExt, 0, sizeof(PaletteExt));
	for (unsigned char i = 0; i < 16; ++i)
		UpdatePaletteEntry(i);
}

void GimeGpu::SetGimeVmode(unsigned char vmode)
{
	if (CC3Vmode != vmode)
	{
		CC3Vmode=vmode;
		SetupDisplay();
#if !USE_NEWTIMING
		BoarderChange=3;
#endif
	}
}

void GimeGpu::SetGimeVres(unsigned char vres)
{
#if USE_NEWTIMING
	if (CC3Vres != vres)
	{
		CC3Vres = vres;
		SetupDisplay();
	}
#else
	if (CC3Vres != vres)
	{
		CC3Vres=vres;
		SetupDisplay();
		BoarderChange=3;
	}
#endif
}

void GimeGpu::SetGimeHorzOffset(unsigned char data)
{
#if USE_NEWTIMING
	if (mImmediate)
	{
		Hoffset = (data << 1);
		HorzOffsetReg = data;
		SetupDisplay();
	}
	else
	{
		NewHoffset = (data << 1);
		HorzOffsetReg = data;
		SetupDisplay();
	}
#else
	if (HorzOffsetReg != data)
	{
		Hoffset=(data<<1);
		HorzOffsetReg=data;
		SetupDisplay();
	}
#endif
}

void GimeGpu::SetGimeBoarderColor(unsigned char data)
{
#if USE_NEWTIMING
	if (mImmediate)
	{
		CC3BoarderColor = data & 63;
		BoarderColor8 = ((CC3BoarderColor & 63) | 128);
		BoarderColor16 = PaletteLookup16[MonType][CC3BoarderColor & 63];
		BoarderColor32 = PaletteLookup32[MonType][CC3BoarderColor & 63];
	}
	else PushLineUpdate([=]()
	{
		CC3BoarderColor = data & 63;
		BoarderColor8 = ((CC3BoarderColor & 63) | 128);
		BoarderColor16 = PaletteLookup16[MonType][CC3BoarderColor & 63];
		BoarderColor32 = PaletteLookup32[MonType][CC3BoarderColor & 63];
	});
#else
	if (CC3BoarderColor != (data & 63) )
	{
		CC3BoarderColor= data & 63;
		SetupDisplay();
		BoarderChange=3;
	}
#endif
}

#if !USE_NEWTIMING
void GimeGpu::SetBoarderChange()
{
	if (BoarderChange >0)
		BoarderChange--;
}

void GimeGpu::InvalidateBoarder()
{
	BoarderChange=5;
}
#endif
void GimeGpu::SetLinesperScreen(unsigned char Lines)
{
	Lines = (Lines & 3);
	LinesperScreen = Lpf[Lines];
	TopBoarder = VcenterTable[Lines];
	// LPF=10 is broken on the original GIME; GIME-X implements it as 210 lines
	// (per Super Extended BASIC Unravelled).
	if (Lines == 2 && GimeXEnabled())
	{
		LinesperScreen = 210;
		TopBoarder = 16;
	}
#if USE_NEWTIMING
	BottomBoarder = (LINESPERSCREEN - 24) - (TopBoarder + LinesperScreen);
#else
	BottomBoarder = 239 - (TopBoarder + LinesperScreen);
#endif
	TopOffScreen = TopOffScreenTable[Lines];
	BottomOffScreen = BottomOffScreenTable[Lines];
}

#if USE_NEWTIMING
//
// Setup color set bit
//
void GimeGpu::SetupColorSet(unsigned char set)
{
	CC2VDGPiaMode &= ~1;
	CC2VDGPiaMode |= set;
	auto colorSetBit = (CC2VDGPiaMode & 1);
	if (CompatMode == 1)
	{
		if (GraphicsMode)
		{
			if (colorSetBit)
				CC3BoarderColor = 63; //63 White 
			else
				CC3BoarderColor = 18; //18 Bright Green
		}
		else
		{
			switch ((colorSetBit << 1) | InvertAll)
			{
				case 0:
					TextFGPalette = 12;
					TextBGPalette = 13;
					break;
				case 1:
					TextFGPalette = 13;
					TextBGPalette = 12;
					break;
				case 2:
					TextFGPalette = 14;
					TextBGPalette = 15;
					break;
				case 3:
					TextFGPalette = 15;
					TextBGPalette = 14;
					break;
			}
		}
	}
	BoarderColor8 = ((CC3BoarderColor & 63) | 128);
	BoarderColor16 = PaletteLookup16[MonType][CC3BoarderColor & 63];
	BoarderColor32 = PaletteLookup32[MonType][CC3BoarderColor & 63];
	auto Temp1 = (CC2VDGPiaMode & 1) << 1 | (Bpp & 1);
	static unsigned int CC2PaletteSet[4] = { 8,0,10,4 };
	PaletteIndex = CC2PaletteSet[Temp1];
	ArtifactsNTSC[0][16] = BoarderColor32;
	ArtifactsNTSC[1][16] = BoarderColor32;
}

//
// Process changes that occurred at horizontal pixel position.
//
void GimeGpu::ProcessCpuLine(unsigned int pixelx)
{
	if (mCpuLine.Index >= mCpuLine.Data.size()) return;

	//  - hsync -|-bp-|-lb-|- active area -|-rb-|- fp -|
	//           _______________________________________
	//  ________/                                       \  hsync
	//                     |- active area -|               rendered

	auto elsapsedPixelTime = mLeftDraw + pixelx;
	while (mCpuLine.Index < mCpuLine.Data.size() && mCpuLine.Data[mCpuLine.Index].first < elsapsedPixelTime)
		mCpuLine.Data[mCpuLine.Index++].second();
}

//
// Mark the beginning of a raster and capture per line variables.
//
void GimeGpu::BeginCpuLine()
{
	// flush any remaining (end of raster for video)
	ProcessCpuLine(912);

	// erase everything last line and keep next line
	mCpuLine.Data.erase(mCpuLine.Data.begin(), mCpuLine.Data.begin() + mCpuLine.Index);

	// capture current clock before hsync
	auto prevLineStart = mCpuLine.LineStartClock;
	mCpuLine.LineStartClock = VCC::gEvents.GetClocks();
	auto diff = mCpuLine.LineStartClock - prevLineStart;

	// adjust time relative to next line, those changes wrap to next line
	for (auto& e : mCpuLine.Data)
		e.first -= diff;

	// prepare for next line
	mCpuLine.Index = 0;
}

//
// Mark the end of a raster line (cpu not video).
//
void GimeGpu::EndCpuLine()
{
}

//
// Push raster update to queue to be applied whilst drawing raster.
//
void GimeGpu::PushLineUpdate(UpdateFunction func)
{
	auto now = VCC::gEvents.GetClocks();
	auto elapsed = now - mCpuLine.LineStartClock;
	mCpuLine.Data.push_back({ elapsed, func });
}
#endif // USE_NEWTIMING

void GimeGpu::SetupDisplay()
{
#if USE_NEWTIMING
	static unsigned int CC2Bpp[8] = { 1,0,1,0,1,0,1,0 };
	static unsigned int CC2LinesperRow[8] = { 12,3,3,2,2,1,1,1 };
	static unsigned int CC3LinesperRow[8] = { 1,1,2,8,9,10,11,16 };
	static unsigned int CC2BytesperRow[8] = { 16,16,32,16,32,16,32,32 };
	static unsigned int CC3BytesperRow[8] = { 16,20,32,40,64,80,128,160 };
	static unsigned int CC3BytesperTextRow[8] = { 32,40,32,40,64,80,64,80 };
	static unsigned int CCPixelsperByte[4] = { 8,4,2,2 };
	static unsigned char Temp1;
#else
	static unsigned char CC2Bpp[8] = { 1,0,1,0,1,0,1,0 };
	static unsigned char CC2LinesperRow[8] = { 12,3,3,2,2,1,1,1 };
	static unsigned char CC3LinesperRow[8] = { 1,1,2,8,9,10,11,16 };
	static unsigned char CC2BytesperRow[8] = { 16,16,32,16,32,16,32,32 };
	static unsigned char CC3BytesperRow[8] = { 16,20,32,40,64,80,128,160 };
	static unsigned char CC3BytesperTextRow[8] = { 32,40,32,40,64,80,64,80 };
	static unsigned char CC2PaletteSet[4] = { 8,0,10,4 };
	static unsigned char CCPixelsperByte[4] = { 8,4,2,2 };
	static unsigned char ColorSet = 0, Temp1;
#endif
	ExtendedText=1;
	GimeXWideMode = false;
	switch (CompatMode)
	{
	case 0:		//Color Computer 3 Mode
		NewStartofVidram=VerticalOffsetRegister*8; 
		GraphicsMode=(CC3Vmode & 128)>>7;
		VresIndex=(CC3Vres & 96) >> 5;
		Bpp=CC3Vres & 3;
		LinesperRow=CC3LinesperRow[CC3Vmode & 7];
		BytesperRow=CC3BytesperRow[(CC3Vres & 28)>> 2];
		PaletteIndex=0;
		if (!GraphicsMode)
		{
			if (CC3Vres & 1)
				ExtendedText=2;
			Bpp=0;
			BytesperRow=CC3BytesperTextRow[(CC3Vres & 28)>> 2];
		}
		else if (GimeXEnabled())
		{
			// GIME-X: $FF98 bit 6 extends the horizontal resolution field
			// (256/320/512/640 bytes per row) and colour resolution 11 is 256 colours.
			static const unsigned short GimeXBytesperRow[8] = { 256,320,512,640,256,320,512,640 };
			if (CC3Vmode & 0x40)
				BytesperRow = GimeXBytesperRow[(CC3Vres & 28) >> 2];
			GimeXWideMode = (Bpp == 3) || (BytesperRow > 160);
		}
		break;

	case 1:					//Color Computer 2 Mode
		CC3BoarderColor=0;	//Black for text modes
#if !USE_NEWTIMING
		BoarderChange=3;
#endif
		NewStartofVidram= (512*CC2Offset)+(VerticalOffsetRegister & 0xE0FF)*8; 
		GraphicsMode=( CC2VDGPiaMode & 16 )>>4; //PIA Set on graphics clear on text
		VresIndex = (CC3Vres & 96) >> 5;
		LinesperRow= CC2LinesperRow[CC2VDGMode];

		if (GraphicsMode)
		{
			Bpp = CC2Bpp[(CC2VDGPiaMode & 15) >> 1];
#if USE_NEWTIMING
			SetupColorSet(CC2VDGPiaMode & 1);
#else
			ColorSet = (CC2VDGPiaMode & 1);
			if (ColorSet == 0)
				CC3BoarderColor = 18; //18 Bright Green
			else
				CC3BoarderColor = 63; //63 White 
			BoarderChange = 3;
#endif
			BytesperRow=CC2BytesperRow[ (CC2VDGPiaMode & 15) >>1 ];
#if !USE_NEWTIMING
			Temp1= (CC2VDGPiaMode &1) << 1 | (Bpp & 1);
			PaletteIndex=CC2PaletteSet[Temp1];
#endif
		}
		else
		{	//Setup for 32x16 text Mode
			Bpp=0;
			BytesperRow=32;
			InvertAll= (CC2VDGPiaMode & 4)>>2;
			LowerCase= (CC2VDGPiaMode & 2)>>1;
#if USE_NEWTIMING
			SetupColorSet(CC2VDGPiaMode & 1);
#else
			ColorSet = (CC2VDGPiaMode & 1);
			Temp1= ( (ColorSet<<1) | InvertAll);
			switch (Temp1)
			{
			case 0:
				TextFGPalette=12;
				TextBGPalette=13;
				break;
			case 1:
				TextFGPalette=13;
				TextBGPalette=12;
				break;
			case 2:
				TextFGPalette=14;
				TextBGPalette=15;
				break;
			case 3:
				TextFGPalette=15;
				TextBGPalette=14;
				break;
			}
#endif
		}
		break;
}
	if(!UserFlipped) ColorInvert= (CC3Vmode & 32)>>5;
	SetLinesperScreen(VresIndex);
	VertCenter = TopBoarder;	// == VcenterTable[VresIndex], except GIME-X 210 lines
	assert(Bpp >= 0 && Bpp < sizeof(CCPixelsperByte));
	PixelsperLine= BytesperRow*CCPixelsperByte[Bpp];
	PixelsperByte=CCPixelsperByte[Bpp];
	if (GimeXWideMode)
	{
		if (Bpp == 3) PixelsperByte = 1;
		PixelsperLine = BytesperRow * PixelsperByte;
		if (PixelsperLine > 640) PixelsperLine = 640;	// wider than the display, clip
	}
	switch (CC3Vmode & 7)
	{
		case 3: UnderlineRow = 7; break;
		case 4: case 5: UnderlineRow = 8; break;
		case 6: case 7: UnderlineRow = 9; break;
		default: UnderlineRow = -1; break;
	}

	// 2 colours with 128 or 160 bytes would be 1024 or 1280 pixels. The GIME has
	// no dot rate for them and falls back to its slowest: a dot is 8 pixels wide,
	// the top bit of every second byte (1986 die, photo of a 1987).
	const bool slowDots = GraphicsMode && !CompatMode && !GimeXWideMode && Bpp == 0 && BytesperRow >= 128;
	if (slowDots)
		PixelsperLine = BytesperRow / 2;

	if (PixelsperLine % 40)
	{
		Stretch = (512/PixelsperLine)-1;
		HorzCenter=64;
	}
	else
	{
		Stretch = (640/PixelsperLine)-1;
		HorzCenter=0;
	}
	VPitch=BytesperRow;
	if ((HorzOffsetReg & 128) && BytesperRow <= 256)
		VPitch=256;
	BoarderColor8=((CC3BoarderColor & 63) |128);
	BoarderColor16=PaletteLookup16[MonType][CC3BoarderColor & 63];
	BoarderColor32=PaletteLookup32[MonType][CC3BoarderColor & 63];
	NewStartofVidram =(NewStartofVidram & VidMask)+DistoOffset; //DistoOffset for 2M configuration
	MasterMode= (GraphicsMode <<7) | (CompatMode<<6)  | ((Bpp & 3)<<4) | (Stretch & 15);
	if (slowDots) MasterMode |= 15;
#if USE_NEWTIMING
	auto hres = ((CC3Vres >> 2) & 7);
	auto hr2 = (hres >> 2) & 1;
	auto hr0 = hres & 1;
	if (CompatMode) hr0 = 0; // no 40/80 column in coco mode, so bit ignored.
	static int vsync[] = { 225, 221, 161, 157, 227, 227, 163, 163 };
	static int bp[] = { 61, 57, 63, 63 };
	static int lb[] = { 106, 110, 44, 48, 104, 104, 42, 42 };
	mClockVSyncFall = vsync[hr2 * 4 + hr0 * 2 + GraphicsMode];
	auto sync_bp = 80 + bp[hr2 * 2 + GraphicsMode];
	mLeftEdge = sync_bp + lb[hr2 * 4 + hr0 * 2 + GraphicsMode];
	mRightEdge = mLeftEdge + (hr0 ? 640 : 512);
	mClockHSync = mRightEdge;
	mLeftDraw = hr0 ? mLeftEdge : (mLeftEdge - 64);
	mLeftDraw -= 16; // 1 clock
#endif
}

void GimeGpu::GimeInit()
{
	//Nothing but good to have.
}

void GimeGpu::GimeReset()
{
	CC2VDGPiaMode=0;
	CC2VDGMode=0;
	CC3Vmode=0;
	CC3Vres=0;
	StartofVidram=0;
	NewStartofVidram=0;
	GraphicsMode=0;
	LowerCase=0;
	InvertAll=0;
	ExtendedText=1;
	HorzOffsetReg=0;
	TagY=0;
	DistoOffset=0;
	MakeRGBPalette();
	MakeCMPpalette();
	ResetPalette256();
#if !USE_NEWTIMING
	BoarderChange=3;
#endif
	CC2Offset=0;
	Hoffset=0;
	VerticalOffsetRegister=0;
#if USE_NEWTIMING
	mTimerCount = 0;
	mTimer = 0;
	mTimerSet = false;
	mFrameFinished = false;
	mLineCount = 0;
	mCpuLine.Index = 0;
	InVBlank = false;
	InHBlank = false;
	if (mHSync || mVSync)
	{
		gGimeGpu.BeginCpuLine();
		HSyncQueueEvents(0);
	}
#endif
}

void GimeGpu::SetVidMask(unsigned int data)
{
	VidMask=data;
}

void GimeGpu::SetVideoBank(unsigned char data)
{
	DistoOffset= data * (512*1024);
	SetupDisplay();
}

void GimeGpu::SetDefaultPalette()
{
	static uint8_t pal[16] = {18,36,11,7,63,31,9,38,0,18,0,63,0,18,0,38};
	for (size_t i = 0; i < 16; ++i)
		SetGimePalette((uint8_t)i, pal[i]);
}

void GimeGpu::MakeRGBPalette()
{
	unsigned char Index=0;
	unsigned char r,g,b;
	for (Index=0;Index<64;Index++)
	{

		PaletteLookup8[1][Index]= Index |128;

		r= ColorTable16Bit [(Index & 32) >> 4 | (Index & 4) >> 2];
		g= ColorTable16Bit [(Index & 16) >> 3 | (Index & 2) >> 1];
		b= ColorTable16Bit [(Index & 8 ) >> 2 | (Index & 1) ];
		PaletteLookup16[1][Index]= (r<<11) | (g << 6) | b;
	//32BIT
		r= ColorTable32Bit [(Index & 32) >> 4 | (Index & 4) >> 2];	
		g= ColorTable32Bit [(Index & 16) >> 3 | (Index & 2) >> 1];	
		b= ColorTable32Bit [(Index & 8 ) >> 2 | (Index & 1) ];		
		PaletteLookup32[1][Index]= (r* 65536) + (g* 256) + b;
	}
}

void GimeGpu::MakeCMPpalette()
{
	double r,g,b;
	unsigned char rr,gg,bb;
	unsigned char Index=0;
	
	int red[] = { 
		0,14,12,21,51,86,108,118,
		113,92,61,21,1,5,12,13,
		50,29,49,86,119,158,179,192,
		186,165,133,94,23,16,23,25,
		116,74,102,142,179,219,243,252,
		251,230,198,155,81,61,52,57,
		253,137,161,189,215,240,253,253,
		251,237,214,183,134,121,116,255
	};
	int green[] = { 
		0,78,69,53,33,4,1,1,
		12,24,31,35,37,51,67,77,
		50,149,141,123,103,77,55,39,
		35,43,53,63,100,119,137,148,
		116,212,204,186,164,137,114,97,
		88,89,96,109,156,179,199,211,
		253,230,221,207,192,174,158,148,
		143,144,150,162,196,212,225,255
	};
	int blue[] = {
		0,20,18,14,10,10,12,19,
		76,135,178,196,148,97,29,20,
		50,38,36,32,28,25,24,78,
		143,207,248,249,228,174,99,46,
		116,58,52,48,44,41,68,132,
		202,250,250,250,251,243,163,99,
		254,104,83,77,82,105,142,188,
		237,251,251,251,252,240,183,255
	};

	float gamma = 1.4F;

	for (Index = 0; Index <= 63; Index++)
	{
		if (Index > 39) { gamma = 1.1F; }
		if (Index > 55) { gamma = 1.0F; }


		r = red[Index] * gamma; if (r > 255) { r = 255; }
		g = green[Index] * gamma; if (g > 255) { g = 255; }
		b = blue[Index] * gamma; if (b > 255) { b = 255; }

		rr= (unsigned char)r;
		gg= (unsigned char)g;
		bb= (unsigned char)b;
		PaletteLookup32[0][Index]= (rr<<16) | (gg<<8) | bb;
		rr=rr>>3;
		gg=gg>>3;
		bb=bb>>3;
		PaletteLookup16[0][Index]= (rr<<11) | (gg<<6) | bb;
		rr=rr>>3;
		gg=gg>>3;
		bb=bb>>3;
		PaletteLookup8[0][Index]=0x80 | ((rr & 2)<<4) | ((gg & 2)<<3) | ((bb & 2)<<2) | ((rr & 1)<<2) | ((gg & 1)<<1) | (bb & 1);
	}
}

unsigned char GimeGpu::SetMonitorType(unsigned char Type)
{
#if USE_NEWTIMING
	if (Type != QUERY)
	{
		MonType = Type & 1;
		for (auto PalNum = 0;PalNum < 16;PalNum++)
			UpdatePaletteEntry((unsigned char)PalNum);

		// the border is looked up in the same colors
		auto updateBorder = [=]()
		{
			BoarderColor16 = PaletteLookup16[MonType][CC3BoarderColor & 63];
			BoarderColor32 = PaletteLookup32[MonType][CC3BoarderColor & 63];
		};
		if (mImmediate) updateBorder();
		else PushLineUpdate(updateBorder);
	}
#else
	unsigned char PalNum = 0;
	int tmp = CC3BoarderColor;
	SetGimeBoarderColor(0);

	if (Type != QUERY)
	{
		MonType = Type & 1;
		for (PalNum = 0;PalNum < 16;PalNum++)
		{
			Palette16Bit[PalNum] = PaletteLookup16[MonType][Palette[PalNum]];
			Palette32Bit[PalNum] = PaletteLookup32[MonType][Palette[PalNum]];
			Palette8Bit[PalNum] = PaletteLookup8[MonType][Palette[PalNum]];
		}
		//		CurrentConfig.MonitorType=MonType;
	}
	SetGimeBoarderColor(tmp);
#endif
	return MonType;
}

void GimeGpu::SetPaletteType()
{
#if USE_NEWTIMING
	int tmp = CC3BoarderColor;
	SetGimeBoarderColor(0);
	MakeCMPpalette();
	SetGimeBoarderColor(tmp);
#else
	int tmp = CC3BoarderColor;
	SetGimeBoarderColor(0);
	MakeCMPpalette();
	SetGimeBoarderColor(tmp);
#endif
}

unsigned char GimeGpu::SetScanLines(unsigned char Lines)
{
	extern SystemState EmuState;
	if (Lines!=QUERY)
	{
		EmuState.ScanLines=Lines;
		Cls(0,&EmuState);
#if !USE_NEWTIMING
		BoarderChange=3;
#endif
	}
	return 0;
}

int GimeGpu::GetBytesPerRow() const
{
	return BytesperRow;
}

unsigned char GimeGpu::GetHorizontalBorderSize() const
{
	return HorzCenter / 2;
}

unsigned short GimeGpu::GetDisplayedPixelsPerLine() const
{
	return PixelsperLine;
}

unsigned int GimeGpu::GetStartOfVidram() const
{
	return StartofVidram;
}

int GimeGpu::GetGraphicsMode() const
{
	return GraphicsMode;
}

void GimeGpu::FlipArtifacts()
{
	if (ColorInvert == 0) { ColorInvert = 1; }
	else { ColorInvert = 0; }
	UserFlipped = true;
}

// Render even/odd 2x2 ntsc pixels
//
// GIME-X extended graphics: 256 colour (1 byte per pixel) and/or rows wider than
// 160 bytes. Pixels are clipped to the 640 (or 512) pixel display width.
//
void GimeGpu::RenderGimeXLine32(const unsigned char* buffer, Surface32& surface, unsigned int start, unsigned int yStride, long xpitch, bool scanLines)
{
	curr_gmode = (Bpp == 3) ? "GIME-X 256 colour" : "GIME-X wide";
	static const unsigned char bitsPerPixel[4] = { 1,2,4,8 };
	const unsigned bits = bitsPerPixel[Bpp & 3];
	const unsigned mask = (1u << bits) - 1;
	const unsigned reps = Stretch + 1u;
	const unsigned limit = PixelsperLine * reps;
	const unsigned base = yStride + 1;
	unsigned x = 0;

	for (unsigned col = 0; col < BytesperRow && x < limit; ++col)
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + x);
#endif
		// keep the original 256 byte wrap for horizontal virtual scrolling
		unsigned off = (BytesperRow <= 256) ? (unsigned char)(Hoffset + col) : (Hoffset + col);
		unsigned char data = buffer[VidMask & (start + off)];
		for (int shift = 8 - (int)bits; shift >= 0 && x < limit; shift -= bits)
		{
			unsigned idx = (data >> shift) & mask;
			unsigned int color = (Bpp == 3) ? Palette256_32Bit[idx] : Palette32Bit[idx];
			for (unsigned r = 0; r < reps && x < limit; ++r, ++x)
			{
				surface[base + x] = color;
				if (!scanLines)
					surface[base + x + xpitch] = color;
			}
		}
	}
}

void GimeGpu::RenderNTSCPixel2x2(Surface32 surface32, size_t surfaceDest, int XpitchDest, unsigned int colorIndex, char scanLines)
{
	colorIndex <<= 1;
	auto colorSetBit = 1^(CC2VDGPiaMode & 1);
	colorIndex += colorSetBit * 128;
	unsigned int colorEven = ArtifactsNTSC[ColorInvert][ArtifactsNTSCIndex[colorIndex]];
	unsigned int colorOdd = ArtifactsNTSC[ColorInvert][ArtifactsNTSCIndex[colorIndex + 1]];
	// render even pixel
	surface32[surfaceDest] = colorEven;
	surface32[surfaceDest + 1] = colorEven;
	if (!scanLines) surface32[surfaceDest + XpitchDest] = colorEven;
	if (!scanLines) surface32[surfaceDest + XpitchDest + 1] = colorEven;
	surfaceDest += 2;
	// render odd pixel
	surface32[surfaceDest] = colorOdd;
	surface32[surfaceDest + 1] = colorOdd;
	if (scanLines) return;
	surface32[surfaceDest + XpitchDest] = colorOdd;
	surface32[surfaceDest + XpitchDest + 1] = colorOdd;
}

// Render one raster line to surface 1bbp Stretch=2
void GimeGpu::RenderPMODE4NTSC(Surface32 surface32, size_t surfaceDest, int XpitchDest, const unsigned char* cocoSrc, char scanLines)
{
	const char cocoBorderPixel = 3; // white

	// left edge bleed
	unsigned char bitPattern = (cocoBorderPixel << 2) + cocoBorderPixel;
	unsigned short HorzBeam = 0;
	unsigned char cocoByte = 0;
	int x = 0;

	// retrieve pixel by pixel
	auto nextPixel = [&]()
	{
		if (x == 0) cocoByte = *cocoSrc++;
		x = (x + 1) & 3;
		unsigned char pixel = (cocoByte >> 6) & 0x3;
		cocoByte <<= 2;
		return pixel;
	};

	// roll in first pixel
	unsigned char nextCocoPixel = nextPixel();
	bitPattern = ((bitPattern << 2) + nextCocoPixel) & 0x3F;

	// for each coco byte
	for (; HorzBeam < BytesperRow; ++HorzBeam) 
	{
#if USE_NEWTIMING
		ProcessCpuLine(HorzCenter + HorzBeam * 16);
#endif

		for (int i = 0; i < 4; ++i)
		{
			// roll in next pixel
			unsigned char nextCocoPixel = nextPixel();
			bitPattern = ((bitPattern << 2) + nextCocoPixel) & 0x3F;
			RenderNTSCPixel2x2(surface32, surfaceDest, XpitchDest, bitPattern, scanLines);
			surfaceDest += 4;
		}
	}

#if USE_NEWTIMING
	ProcessCpuLine(HorzCenter + BytesperRow * 16);
#endif

	// end of line pixels (ntsc bleed with border)
	bitPattern = ((bitPattern << 2) + cocoBorderPixel) & 0x3F;
	RenderNTSCPixel2x2(surface32, surfaceDest, XpitchDest, bitPattern, scanLines);
	surfaceDest += 4;
	bitPattern = ((bitPattern << 2) + cocoBorderPixel) & 0x3F;
	RenderNTSCPixel2x2(surface32, surfaceDest, XpitchDest, bitPattern, scanLines);
}
