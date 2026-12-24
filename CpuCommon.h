#pragma once

//  Copyright 2015 by Joseph Forgion
//  This file is part of VCC (Virtual Color Computer).
//
//  VCC (Virtual Color Computer) is free software: you can redistribute it and/or
//  modify it under the terms of the GNU General Public License as published by
//  the Free Software Foundation, either version 3 of the License, or
//  (at your option) any later version.
//
//  VCC (Virtual Color Computer) is distributed in the hope that it will be
//  useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License along
//  with VCC. If not, see <http://www.gnu.org/licenses/>.
//
//  2025/05/22 - Craig Allsop - Interrupt handling.
//

// no includes here, included by 6809.c, 6309.c

//
// Access cc flags as boolean
//
static inline bool CC(char flag) 
{
	return cc[flag] ? true : false; 
}

//
// Interrupt lines reading from output of the latch
//
static inline bool FIRQ() { return InterruptLatch & Bit(INT_FIRQ) ? true : false; }
static inline bool IRQ() { return InterruptLatch & Bit(INT_IRQ) ? true : false; }
static inline bool NMI() { return InterruptLatch & Bit(INT_NMI) ? true : false; }

//
// The cpu sees an interrupt line some time after it is asserted, INTERRUPT_DELAY
// clocks (of 14.318 MHz). No event is queued for it: the time of the edge is kept
// and compared when the lines are latched, only while a line is waiting.
//
static constexpr unsigned int INTERRUPT_DELAY = 16;
static unsigned long long InterruptDue[IS_MAX][INT_NMI + 1];	// when asserted, and the delay
static unsigned char InterruptWaiting[IS_MAX];	// asserted, not seen by the cpu yet
static bool AnyInterruptWaiting = false;

//
// Horizontal sync falls close to a cpu cycle. At 1.79 MHz a 1986 GIME's comes just
// in time to be seen a cycle sooner than a 1987's (measured, Luc Dion's GIMESCOR).
//
static inline unsigned int InterruptDelay(InterruptSource src)
{
	const bool gime86 = GimeTimerOffset() == 2;
	if (src == IS_PIA0_HSYNC && gime86 && EmuState.DoubleSpeedFlag)
		return INTERRUPT_DELAY - 8;
	return INTERRUPT_DELAY;
}

static inline void AssertInterruptLine(InterruptSource src, Interrupt interrupt)
{
	if (InterruptLine[src] & Bit(interrupt))
		return;
	InterruptLine[src] |= Bit(interrupt);
	InterruptWaiting[src] |= Bit(interrupt);
	InterruptDue[src][interrupt] = VCC::gEvents.GetTotalClocks() + InterruptDelay(src);
	AnyInterruptWaiting = true;
}

static inline void DeassertInterruptLine(InterruptSource src, Interrupt interrupt)
{
	InterruptLine[src] &= BitMask(interrupt);
	InterruptWaiting[src] &= BitMask(interrupt);
}

static void UpdateWaitingInterrupts()
{
	const auto now = VCC::gEvents.GetTotalClocks();
	AnyInterruptWaiting = false;
	for (int is = 0; is < IS_MAX; ++is)
	{
		for (int i = INT_IRQ; i <= INT_NMI; ++i)
		{
			const auto interrupt = static_cast<Interrupt>(i);
			if ((InterruptWaiting[is] & Bit(interrupt)) && now > InterruptDue[is][i])
				InterruptWaiting[is] &= BitMask(interrupt);
		}
		if (InterruptWaiting[is])
			AnyInterruptWaiting = true;
	}
}

//
// Latch the interrupt lines
// This done per instruction top of state A (see figure 15, 6809 spec) and also waiting in SYNC
//
static inline void LatchInterrupts()
{
	if (AnyInterruptWaiting)
		UpdateWaitingInterrupts();

	uint8_t OR = 0;
	for (int is = 0; is < IS_MAX; ++is)
		OR |= InterruptLine[is] & ~InterruptWaiting[is];

	// clock next input
	InterruptLatch = OR;
}

//
// Clear the nmi interrupt
//
static inline void ClearNMI()
{
	DeassertInterruptLine(IS_NMI, INT_NMI);
	LatchInterrupts();
}

//
// Clear state of all interrupt lines
//
static inline void ClearInterrupts()
{
	for (int is = 0; is < IS_MAX; ++is)
		InterruptLine[is] = InterruptWaiting[is] = 0;
	InterruptLatch = 0;
}

