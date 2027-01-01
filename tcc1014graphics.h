#ifndef __TCC1014GRAPHICS_H__
#define __TCC1014GRAPHICS_H__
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

#include "defines.h"
#include "Event.h"
#include <vector>

static unsigned char Lpf[4]={192,199,225,225}; // 2 is really undefined but I gotta put something here.
static unsigned char VcenterTable[4] = { 25,19,8,8 };
#if USE_NEWTIMING
static unsigned char TopOffScreenTable[4] = { 11,15,11,11 };
#else
static unsigned char TopOffScreenTable[4] = { 11,14,11,11 };
#endif
static unsigned char BottomOffScreenTable[4] = { 5,1,5,5 };

struct GimeGpu
{
	using Surface32 = VCC::VideoArray<unsigned int, 640 * 480>;

#if USE_NEWTIMING
	template <typename A, typename B> using Pair = std::pair<A, B>;
	template <typename T> using Vector = std::vector<T>;
	using UpdateFunction = std::function<void()>;
	using SyncFunction = std::function<void(int)>;

	GimeGpu(SyncFunction hSync, SyncFunction vSync);
#endif
	GimeGpu();
	void Close();

	unsigned int VidMask = 0x1FFFF;
	unsigned char VresIndex = 0;
	unsigned char CC2Offset = 0, CC2VDGMode = 0, CC2VDGPiaMode = 0;
	unsigned short VerticalOffsetRegister = 0;
	unsigned char CompatMode = 0;
	unsigned char MonType = 1;
	unsigned char CC3Vmode = 0, CC3Vres = 0, CC3BoarderColor = 0;
	unsigned int StartofVidram = 0, NewStartofVidram = 0;
	unsigned char LinesperScreen = 0;
	unsigned char Bpp = 0;
	unsigned char LinesperRow = 1;
	unsigned short BytesperRow = 32;	// up to 640 with GIME-X extended rows
	unsigned char GraphicsMode = 0;
	unsigned char TextFGColor = 0, TextBGColor = 0;
	unsigned char TextFGPalette = 0, TextBGPalette = 0;
	unsigned char PaletteIndex = 0;
	unsigned short PixelsperLine = 0, VPitch = 32;
	unsigned char Stretch = 0, PixelsperByte = 0;
	unsigned char HorzCenter = 0, VertCenter = 0;
	unsigned char LowerCase = 0, InvertAll = 0, ExtendedText = 1;
	unsigned char HorzOffsetReg = 0;
	unsigned char Hoffset = 0;
	unsigned char NewHoffset = 0;
	unsigned int RowAddress = 0;	// video memory address of the row being drawn
	unsigned int RowLine = 0;		// line within that row
	bool RowStepped = false;		// has moved on to the line now running
	unsigned char VertScroll = 0;
	unsigned char UnderlineRow = 0;
	unsigned int BoarderColor32 = 0;
	unsigned short BoarderColor16 = 0;
	unsigned char BoarderColor8 = 0;
	unsigned int DistoOffset = 0;
	bool InVBlank = false;
	bool InHBlank = false;
#if !USE_NEWTIMING
	unsigned char BoarderChange = 3;
#endif
	unsigned char MasterMode = 0;
	unsigned char ColorInvert = 1;
	unsigned char BlinkState = 1;
	unsigned char TopBoarder = 0, BottomBoarder = 0, TopOffScreen = 0, BottomOffScreen = 0;
	bool UserFlipped = false;
	unsigned int last_mmode = 0;
	const char* curr_gmode = "";
	const char* last_gmode = "";
	unsigned char  Palette[16] = { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 };		//Coco 3 6 bit colors
	unsigned char  Palette8Bit[16] = { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 };
	unsigned short Palette16Bit[16] = { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 };	//Color values translated to 16bit 32BIT
	unsigned int   Palette32Bit[16] = { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 };	//Color values translated to 24/32 bits
	// GIME-X: 3 extra (LSB) colour bits per palette entry (R,G,B in bits 2..0)
	unsigned char  PaletteExt[16] = { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0 };
	// GIME-X: 256-colour palette, 9-bit rrrgggbbb and translated 32 bit colours
	unsigned short Palette256[256] = {};
	unsigned int   Palette256_32Bit[256] = {};
	// true while a GIME-X extended graphics mode (256 colour or >160 byte rows) is active
	bool GimeXWideMode = false;

	//This routine gets called every time a software video register get updated.
	void SetupDisplay();
	int Pmode4MonType() const;
	void TogBlinkState();

	// Bytes from one row to the next. With HVEN set it is 256 whatever the
	// row holds, attributes included (checked on a real CoCo 3).
	unsigned int RowPitch() const
	{
		return (HorzOffsetReg & 128) ? 256 : VPitch * ExtendedText;
	}

	// The GIME walks through video memory row by row: after the last line
	// of a row it moves on by the pitch of the moment. So a change of mode
	// or row height part way down only affects the rows after it, and the
	// vertical scroll is read once, at the top of the picture. Checked
	// against a real CoCo 3 with ROWTEST.
	void BeginPicture()
	{
		StartofVidram = NewStartofVidram;
		const unsigned int scroll = CompatMode == 0 ? VertScroll : 0;
		RowLine = scroll % LinesperRow;
		RowAddress = StartofVidram;
		if ((CC3Vmode & 7) != 7)	// one row, repeated down the screen
			RowAddress += (scroll / LinesperRow) * RowPitch();
	}

	// The GIME counts lines in four bits, and a row ends when the next count
	// has the bits that the row height asks for. So a new height in the middle
	// of a row can come too late for that row to end where it would have.
	bool RowEnds(unsigned int count) const
	{
		if (CompatMode)
			return count >= LinesperRow;
		switch (CC3Vmode & 7)
		{
		case 0: return true;
		case 1: return (count & 1) != 0;
		case 2: return (count & 2) != 0;
		case 3: return (count & 8) != 0;
		case 4: return (count & 9) == 9;
		case 5: return (count & 10) == 10;
		case 6: return (count & 11) == 11;
		default: return count == 16;
		}
	}

	void NextPictureLine()
	{
		if (!RowEnds(++RowLine))
		{
			RowLine &= 15;
			return;
		}
		RowLine = 0;
		if ((CC3Vmode & 7) != 7)
			RowAddress += RowPitch();
	}

	// Call before a register that changes the mode is written. The GIME decides
	// in each line whether the row above it has ended, as the picture starts
	// (a little sooner on the 1987). If that has passed, move on in the mode as
	// it was. Otherwise the line is still to move on when it is drawn.
	void MeetRowStep();

	// The picture line about to be drawn is the first, or the next one.
	void BeginPictureLine(int y)
	{
		if (!y)
			BeginPicture();
		else if (!RowStepped)
			NextPictureLine();
		RowStepped = false;
	}

	unsigned int GetYStride(int y, unsigned int pitch)
	{
		return (((y + VertCenter) * 2) * pitch) + HorzCenter - 1;
	}

	unsigned char GetFontRowCC3(unsigned char ch, unsigned int line)
	{
		extern unsigned char cc3Fontdata8x12[];
		if (line > 11) return 0;
		return cc3Fontdata8x12[ch * 12 + line];
	}


	int GetLinesPerScreen() const { return LinesperScreen; }
	int GetBytesPerRow() const;
	int GetGraphicsMode() const;
	unsigned char GetHorizontalBorderSize() const;
	unsigned char SetMonitorType(unsigned char Type);
	unsigned char SetScanLines(unsigned char Lines);
	unsigned int GetStartOfVidram() const;
	unsigned short GetDisplayedPixelsPerLine() const;
	void SetLinesperScreen(unsigned char Lines);
	void FlipArtifacts();
	void GimeInit();
	void GimeReset();
#if !USE_NEWTIMING
	void InvalidateBoarder();
	void SetBoarderChange();
#endif
	void SetCompatMode(unsigned char Register);
	void SetGimeBoarderColor(unsigned char data);
	void SetGimeHorzOffset(unsigned char data);
	void SetGimePalette(unsigned char palette, unsigned char color);
	// GIME-X palette extensions
	void SetGimePaletteExt(unsigned char palette, unsigned char ext);
	void SetPalette256FromPalette0(unsigned char index);
	void ResetPalette256();
	void SetGimeVdgMode(unsigned char VdgMode);
	void SetGimeVdgMode2(unsigned char Vdgmode2);
	void SetGimeVdgOffset(unsigned char Offset);
	void SetVerticalScroll(unsigned char scroll);
	void SetGimeVmode(unsigned char vmode);
	void SetGimeVres(unsigned char vres);
	void SetPaletteType();
	void SetVerticalOffsetRegister(unsigned short Register);
	void SetVideoBank(unsigned char data);
	void SetVidMask(unsigned int data);
	bool CopyPalette(const GimeGpu& other);
	void SetDefaultPalette();

	void DrawTopBoarder8(SystemState* DTState);
	void DrawTopBoarder16(SystemState* DTState);
	void DrawTopBoarder24(SystemState* /*DTState*/);
	void DrawTopBoarder32(SystemState* DTState);

	void DrawBottomBoarder8(SystemState* DTState);
	void DrawBottomBoarder16(SystemState* DTState);
	void DrawBottomBoarder24(SystemState* DTState);
	void DrawBottomBoarder32(SystemState* DTState);

	void UpdateScreen8(SystemState* US8State);
	void UpdateScreen16(SystemState* USState16);
	void UpdateScreen24(SystemState* /*USState24*/);
	void UpdateScreen32(SystemState* USState32);
	void UpdateScreen32To(unsigned char* buffer, unsigned int* surface, int lineCounter, int surfacePitch, bool scanLines);

#if USE_NEWTIMING
	void SetupColorSet(unsigned char set);

	// mark the beginning of a new line ready to capture events
	void BeginCpuLine();

	// finalize the current line
	void EndCpuLine();

	// push a change into the line history
	void PushLineUpdate(UpdateFunction func);

	// updates the timer value (on write to $ff94/$ff95)
	void SetTimer(unsigned int time);

	// restart the timer (on write to init1)
	void ResetTimer();

	// true when current frame has completed (for one call, auto resets)
	bool FrameFinished();

	// returns the time from start of the line
	VCC::Event::Clocks GetLineStartClock() { return mCpuLine.LineStartClock; }
#endif

private:
	void RenderNTSCPixel2x2(Surface32 surface32, size_t surfaceDest, int XpitchDest, unsigned int colorIndex, char scanLines);
	void RenderPMODE4NTSC(Surface32 surface32, size_t surfaceDest, int XpitchDest, const unsigned char* cocoSrc, char scanLines);
	// GIME-X extended graphics line (256 colour / wide rows), 32 bit surface
	void RenderGimeXLine32(const unsigned char* buffer, Surface32& surface, unsigned int start, unsigned int yStride, long xpitch, bool scanLines);
	unsigned int PaletteColor32(unsigned char color6, unsigned char ext) const;
	void UpdatePaletteEntry(unsigned char palette);

	static void MakeRGBPalette();
	static void MakeCMPpalette();

#if USE_NEWTIMING
	void TimerRestart();

	// retrigger timer interrupt after reaching zero
	void TimerRetrigger();

	// issue the timer interrupt, retriggers
	void TimerInterrupt(int delay);

	// decrement the timer counter and set interrupt at zero
	void DecrementTimerAndSet();

	// process changes up to pixel x coordinate
	void ProcessCpuLine(unsigned int pixelx);

	// draw regions (top, active, bottom)
	void DrawTopBorder();
	void DrawActiveArea();
	void DrawBottomBorder();

	// draw single raster line
	void DrawRaster();

	// when hsync/vsync falls
	void VSyncFall();
	void HSyncFall();
	void VBlank();

	// issue hsync/vsync interrupts
	void VSYNC(int level);
	void HSYNC(int level);

	// queue next hsync fall/rise event & gime hsync interrupt
	void HSyncQueueEvents(int offset = 0);

	static auto constexpr VIDEO_LINES = 263;
	static auto constexpr VSYNC_RISE = 4;

	static auto constexpr CLK_HSYNC = 80;
	static auto constexpr CLK_LINE = 912;
	static auto constexpr CLK_TIMER_IRQ_ISSUE_DELAY = 16; // 3.3
	static auto constexpr CLK_TIMER_IRQ_RESET_DELAY = 8; // 3.4
	static auto constexpr CLK_TIMER_DECR_DELAY = 912 - 16;
	static auto constexpr CLK_VSYNC_RISE = CLK_LINE * VSYNC_RISE;

	using UpdateVector = Vector<Pair<VCC::Event::Clocks, UpdateFunction>>;

	struct CpuLineUpdates
	{
		size_t Index;
		UpdateVector Data;
		VCC::Event::Clocks LineStartClock;
	};

	CpuLineUpdates mCpuLine;	// the line history
	int mClockVSyncFall;		// vsync fall time from last hsync fall
	int mClockHSync;			// hsync (gime)
	int mLeftEdge;				// pixels to left screen edge
	int mRightEdge;				// pixels to right screen edge
	int mLeftDraw;				// offset from real pixel to left screen edge
	size_t mLineCount;			// current line globally
	size_t mTimerCount;			// current timer countdown
	size_t mTimer;				// current timer value in lines
	bool mTimerSet;				// flag if timer interrupt is ready to fire
	bool mFrameFinished;		// flag when frame completed
	bool mImmediate;			// flag when instance is immediate mode
	SyncFunction mHSync;		// called on hsync
	SyncFunction mVSync;		// called on vsync
#endif
};

//
// notes:
// 3.3 - fast timer delay before issued (mpatdemo)
// 3.4 - slow timer delay after reset when crossing hsync

extern GimeGpu gGimeGpu;

#endif
