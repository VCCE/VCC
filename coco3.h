#ifndef __COCO3_H__
#define __COCO3_H__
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

struct DisplayDetails
{
	int contentRows = 0;
	int topBorderRows = 0;
	int bottomBorderRows = 0;

	int contentColumns = 0;
	int leftBorderColumns = 0;
	int rightBorderColumns = 0;
};

#if !USE_NEWTIMING
void SetClockSpeed(unsigned int Cycles);
#endif
DisplayDetails GetDisplayDetails(const int clientWidth, const int clientHeight);
void SetSndOutMode(unsigned char);
float RenderFrame (SystemState *, _LARGE_INTEGER&);

void SetTimerClockRate (unsigned char);	
void RestartInterruptTimer(unsigned int);
void SetMasterTickCounter(unsigned int);
// GIME revision: the timer runs value+2 counts on the 1986 GIME, value+1 on the 1987 GIME (and GIME-X)
void SetGime87(bool gime87);
bool GetGime87();
unsigned int GimeTimerOffset();
void MiscReset();
void PasteBASICWithNew();
void PasteBASIC();
void PasteText();
void QueueText(const char *);
void CopyText();
unsigned int SetAudioRate(unsigned int);
unsigned int GetAudioRate();

#endif
