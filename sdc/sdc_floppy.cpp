//#define USE_LOGGING
//#define USE_STAMPEDLOG
//#define USE_LOGFILE
//======================================================================
// SDC simulator.  EJ Jaquay 2025
//
// This file is part of VCC (Virtual Color Computer).
// Vcc is Copyright 2015 by Joseph Forgione
//
// VCC (Virtual Color Computer) is free software, you can redistribute
// and/or modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation, either version 3 of
// the License, or (at your option) any later version.
//
// VCC (Virtual Color Computer) is distributed in the hope that it will
// be useful, but WITHOUT ANY WARRANTY; without even the implied
// warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
// See the GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with VCC (Virtual Color Computer).  If not, see
// <http://www.gnu.org/licenses/>.
//
//======================================================================

//----------------------------------------------------------------------
//  $FF40 ; Control register (write)
//      Bit 7 halt flag 0 = disabled 1 = enabled
//      Bit 6 drive select 3 or side select
//      Bit 5 density flag 0 = single 1 = double
//      Bit 4 write precompensation 0 = no precomp 1 = precomp
//      Bit 3 drive motor enable 0 = motors off 1 = motors on
//      Bit 2 drive select 2
//      Bit 1 drive select 1
//      Bit 0 drive select 0
//
//  $FF48 ; Command register (write)
//      high order nibble; low order nibble type; command
//      0x0 ;   I ; Restore
//      0x1 ;   I ; Seek
//      0x2 ;   I ; Step
//      0x4 ;   I ; Step in
//      0x5 ;   I ; Step out
//      0x8 ;  II ; Read sector
//      0x9 ;  II ; Read sector mfm
//      0xA ;  II ; write sector
//      0xB ;  II ; write sector mfm
//      0xC ; III ; read address
//      0xD ; III ; force interrupt
//      0xE ; III ; read track
//      0xF ;  IV ; write track
//      low order nibble
//      type ; meanings
//        I ; b3 head loaded, b2 track verify , b1-b0 step rate
//       II ; b3 side compare enable, b2 delay, b1 side, b0 0
//      III ; b2 delay others 0
//       IV ; interrupt control b3 immediate, b2 index pulse, b1 notready, b0 ready
//
//  The becker port (drivewire) uses port $FF41 for status and port $FF42
//  for data so these must be always allowed for becker.dll to work.
//
//  NOTE: Stock SDCDOS does not support the becker ports, it expects
//  drivewire to be on the bitbanger ports. RGBDOS does, however, and will
//  still work with sdc.dll installed.
//
//----------------------------------------------------------------------

//#include <vcc/util/logger.h>
#include "sdc.h"

//----------------------------------------------------------------------
// Floppy globals
//----------------------------------------------------------------------

// Floppy Status bits.
#define FLP_READY     0      // No status bits set
#define FLP_BUSY      0x01   // b0 Busy, command is executing
#define FLP_NOTREADY  0x80   // b7 Not ready (no disk inserted)

#define FLP_READERR   0x08   // b3 Read error (CRC) types I & II
#define FLP_WRITEERR  0x20   // b5 Write error (Fault)
#define FLP_READONLY  0x40   // b6 Write protected

// Note: bits 1,2,and 4 depend on command type
// Type I commands: RESTORE,SEEK,STEP 
#define FLP_INDEX     0x02   // b1 INDEX
#define FLP_TRKZERO   0x04   // b2 Track 0
#define FLP_SEEKERR   0x10   // b4 Seek track error
// Type II/III comands: READ, WRITE
#define FLP_DATAREQ   0x02   // b1 DRQ, data is ready
#define FLP_DATALOST  0x04   // b2 Lost data, CPU failed to service DRQ
#define FLP_RNF       0x10   // b4 Record (sector) Not Found

// Times are in hsyncs, 63.5 microseconds each
#define STEPTIME      10     // Seek or step complete
#define RESTORETIME   100    // Restore complete
#define FAILTIME      20     // Rejected command complete
#define ENDTIME       2      // Command complete after last data byte
#define LOSTTIME      2000   // Data not taken, command gives up
#define REVTIME       3150   // One disk revolution, 200 milliseconds
#define INDEXTIME     30     // Width of index pulse

//Control register masks
#define CTRL_DRIVE0     0x01
#define CTRL_DRIVE1     0x02
#define CTRL_DRIVE2     0x04
#define CTRL_MOTORON    0x08
#define CTRL_WRTPRECMP  0x10
#define CTRL_INTENABLE  0x20
#define CTRL_SIDESELECT 0x40
#define CTRL_HALTFLAG   0x80

// Floppy controller commands
enum CommandType {
    RESTORE,        //00
    SEEK,           //01
    STEP,           //02
    STEPUPD,        //03
    STEPIN,         //04
    STEPINUPD,      //05
    STEPOUT,        //06
    STEPOUTUPD,     //07
    READSECTOR,     //08
    READSECTORM,    //09
    WRITESECTOR,    //10
    WRITESECTORM,   //11
    READADDRESS,    //12
    FORCEINTERUPT,  //13
    READTRACK,      //14
    WRITETRACK,     //15
    IDLE = 255
};

void FloppyCommand(unsigned char);
void FloppyRestore();
void FloppySeek();
void FloppyStep(int);
void FloppyStartRead();
bool FloppyLoadSector();
void FloppyLoadAddress();
void FloppyReject(unsigned char);
void TypeOneDone();
void RejectDone();
void CommandDone();
void CommandFail(unsigned char);
void DecodeControlRegister(unsigned char); 
unsigned int FloppyLSN(unsigned int,unsigned int,unsigned int,unsigned int);
static unsigned char FloppyReadByte();

typedef void (*DelayedFunc)(void);
static struct {
    bool active;
    int remaining_hsyncs;
    DelayedFunc func;
} DelayedExec;

void delay_execution(int count, DelayedFunc func);
void cancel_delayed_execution();

//================================================================
// Floppy state variables
//================================================================
//
static unsigned char DataReg = 0;
static unsigned char FlopDrive = 0;
static unsigned char FlopTrack = 0;
static unsigned char FlopSide = 0;
static unsigned char FlopSector = 0;
static unsigned char FlopStatus = FLP_READY; // All bits clear
static DWORD FlopRdLen = 0;            // Bytes in read buffer, 0 = not loaded
static DWORD FlopRdPos = 0;            // Next byte to read
static unsigned char FlopRdBuf[256];
static unsigned char FlopRejectStatus = 0; // Final status of rejected command
static int StepDirection = 1;          // Direction of last step, +1 = in
static bool TypeOneStatus = true;      // Status bits are for a type I command
static unsigned char FlopHaltEnable=0;
static unsigned char FlopNMIenable=0;
static unsigned char FlopMotorOn=0;
static unsigned int IOWaiter=0;        // Command timeout counter
static CommandType  CurrentCmd=IDLE;   // Current command
static unsigned int CmdQualifier;      // Command qualifier bits

// Debuging metrics
static uint32_t hsync_clock=0;   // Increment on hsync (Ping)
static uint32_t data_sum = 0;    // Total DataReg values sent this command

//================================================================

unsigned char FloppyPortRead(unsigned char port)
{
    // Any floppy port read disables halt
    FlopHaltEnable = 0;

    unsigned int temp=0;
    switch (port) {
   // Floppy status 
    case 0x48:
        temp = FlopStatus;
        // Drivers may watch for index pulses to see that a disk is turning
        if (TypeOneStatus && FlopMotorOn && FlopDrive < 2
                && gCocoDisk[FlopDrive].hFile != INVALID_HANDLE_VALUE
                && (hsync_clock % REVTIME) < INDEXTIME)
            temp |= FLP_INDEX;
        break;
    // Floppy track 
    case 0x49:
        temp = FlopTrack;
        break;
    // Floppy sector 
    case 0x4A:
        temp = FlopSector;
        break;
    // Floppy data
    case 0x4B:
        // Nitros rb1773 driver uses DataReg echo to verify drive exists 
        temp = (FlopStatus & FLP_DATAREQ) ? FloppyReadByte() : DataReg;
        break;
    default:
        break;
    }

#ifdef USE_STAMPEDLOG
    if (port == 0x4B) {
        if (CurrentCmd==IDLE) {
            LOG_STAMPED(hsync_clock,"floppy idle read data %02x",temp);
        } else {
            LOG_STAMPED(hsync_clock,"floppy read data"); //gives count
            data_sum += temp;
        }
    } else {
        LOG_STAMPED(hsync_clock,"floppy read port %02x %02x",port,temp);
    }
#endif

    return temp;
}

void FloppyPortWrite(unsigned char data, unsigned char port)
{
    switch (port) {
    // Floppy control
    case 0x40:
        DecodeControlRegister(data);
        break;
    // Becker data (future)
    case 0x42:
        break;
    // Floppy command
    case 0x48:
        FloppyCommand(data);
        break;

    // set track
    case 0x49:
        LOG_STAMPED(hsync_clock,"floppy set track %d",data);
        FlopTrack = data;
        break;
    // set sector
    case 0x4A:
        FlopSector = data;
        LOG_STAMPED(hsync_clock,"floppy set sector %d lsn %d",
            data, FloppyLSN(FlopDrive,FlopTrack,FlopSide,FlopSector));
        break;

    // write data byte
    case 0x4B:
        // Data for write commands is discarded, they are not implemented
        LOG_STAMPED(hsync_clock,"floppy write data reg %02x",data);
        DataReg = data;
        break;
    }
    return;
}

//------------------------------------------------
// Disk control 
//  b7 halt enable flag
//  b6 select drive 3, select side
//  b5 double density, NMI enable flag
//  b4 write precompensation
//  b3 drive motor
//  b2 select drive 2
//  b1 select drive 1
//  b0 select drive 0
//------------------------------------------------
void DecodeControlRegister(unsigned char data)  {

    FlopHaltEnable = (data & CTRL_HALTFLAG)   ? 1 : 0;
    FlopSide       = (data & CTRL_SIDESELECT) ? 1 : 0;
    FlopNMIenable  = (data & CTRL_INTENABLE)  ? 1 : 0;
    FlopMotorOn    = (data & CTRL_MOTORON)    ? 1 : 0;

    // Detect changes to drive or side?
    FlopDrive = 4;
    if (data & CTRL_DRIVE0)
        FlopDrive = 0;
    if (data & CTRL_DRIVE1)
        FlopDrive = 1;
    if (data & CTRL_DRIVE2)
        FlopDrive = 2;
    if (FlopSide && FlopDrive == 4) {
        FlopSide = 0;
        FlopDrive = 3;
    }

    LOG_STAMPED(hsync_clock,
        "floppy decode control dr:%d si:%d halt:%d ienab:%d Mot:%d",
         FlopDrive, FlopSide, FlopHaltEnable, FlopNMIenable, FlopMotorOn);
}

//------------------------------------------------
// floppy command.
//------------------------------------------------
void FloppyCommand(unsigned char data)
{
    // A new command replaces any that is still pending
    cancel_delayed_execution();
    IOWaiter = 0;
    FlopRdLen = 0;
    FlopRdPos = 0;

    // BUSY remains true while controller is doing command
    FlopStatus = FLP_BUSY;

    CurrentCmd = static_cast<CommandType>(data >> 4);
    CmdQualifier = data & 0xF;
    TypeOneStatus = (CurrentCmd <= STEPOUTUPD);

    switch (CurrentCmd) {
    case RESTORE:
        LOG_STAMPED(hsync_clock,"floppy RESTORE");
        FloppyRestore();
        break;
    case SEEK:
        LOG_STAMPED(hsync_clock,"floppy SEEK");
        FloppySeek();
        break;
    case STEP:
    case STEPUPD:
        LOG_STAMPED(hsync_clock,"floppy STEP");
        FloppyStep(StepDirection);
        break;
    case STEPIN:
    case STEPINUPD:
        LOG_STAMPED(hsync_clock,"floppy STEPIN");
        FloppyStep(1);
        break;
    case STEPOUT:
    case STEPOUTUPD:
        LOG_STAMPED(hsync_clock,"floppy STEPOUT");
        FloppyStep(-1);
        break;
    case READSECTOR:
    case READSECTORM:
        LOG_STAMPED(hsync_clock,"floppy READSECTOR");
        FloppyStartRead();
        break;
    case WRITESECTOR:
    case WRITESECTORM:
        LOG_STAMPED(hsync_clock,"floppy WRITESECTOR");
        FloppyReject(FLP_READONLY);
        break;
    case READADDRESS:
        LOG_STAMPED(hsync_clock,"floppy READADDRESS");
        FloppyStartRead();
        break;
    case FORCEINTERUPT:
        LOG_STAMPED(hsync_clock,"floppy FORCEINTERRUPT");
        // Ends the command. Only the immediate interrupt bit (b3) causes an
        // interrupt, OS9 drivers use $D0 to reset without getting an NMI.
        CurrentCmd = IDLE;
        FlopStatus = FLP_READY;
        TypeOneStatus = true;
        if ((CmdQualifier & 8) && FlopNMIenable)
            AssertNMI();
        break;
    case READTRACK:
        LOG_STAMPED(hsync_clock,"floppy READTRACK");
        FloppyReject(FLP_RNF);
        break;
    case WRITETRACK:
        LOG_STAMPED(hsync_clock,"floppy WRITETRACK");
        FloppyReject(FLP_READONLY);
        break;
    case IDLE: // Not a command
        break;
    }
}

//----------------------------------------------------------------------
// Command complete
//----------------------------------------------------------------------
void CommandDone()
{
    CurrentCmd = IDLE;

    IOWaiter = 0;
    FlopRdLen = 0;
    FlopRdPos = 0;
    FlopStatus &= ~FLP_BUSY;
    FlopStatus &= ~FLP_DATAREQ;

#ifdef USE_STAMPEDLOG
{
    LOG_STAMPED(hsync_clock,"floppy command DONE sum %d NMI:%d",data_sum,FlopNMIenable);
    data_sum = 0;
}
#endif

    if (FlopNMIenable)
        AssertNMI();
}

//----------------------------------------------------------------------
// End command with an error. Drivers wait for the interrupt so it must
// happen for failed commands too.
//----------------------------------------------------------------------
void CommandFail(unsigned char status)
{
    FlopStatus = status;
    CommandDone();
}

//----------------------------------------------------------------------
// Fail a command after a delay. The driver may not have the interrupt
// enabled until after it has written the command.
//----------------------------------------------------------------------
void FloppyReject(unsigned char status)
{
    FlopRejectStatus = status;
    delay_execution(FAILTIME,RejectDone);
}

void RejectDone()
{
    CommandFail(FlopRejectStatus);
}

//----------------------------------------------------------------------
// Restore, seek, or step complete
//----------------------------------------------------------------------
void TypeOneDone()
{
    if (FlopTrack == 0) FlopStatus |= FLP_TRKZERO;
    CommandDone();
}

//----------------------------------------------------------------------
// floppy restore
//----------------------------------------------------------------------
void FloppyRestore()
{
    DLOG("FloppyRestore\n");
    FlopTrack = 0;
    delay_execution(RESTORETIME,TypeOneDone);
}

//----------------------------------------------------------------------
// floppy seek. The driver puts the current track in the track register
// and the wanted track in the data register.
//----------------------------------------------------------------------
void FloppySeek()
{

    DLOG("FloppySeek drive %d side %d track %d data %d\n",
        FlopDrive,FlopSide,FlopTrack,DataReg);

    StepDirection = (DataReg < FlopTrack) ? -1 : 1;
    FlopTrack = DataReg;
    delay_execution(STEPTIME,TypeOneDone);
}

//----------------------------------------------------------------------
// floppy step. Command bit 4 says to update the track register. Head
// position is not kept apart from the track register, so a step that
// does not update it has no effect.
//----------------------------------------------------------------------
void FloppyStep(int direction)
{
    StepDirection = direction;
    if (CurrentCmd & 1) {
        if (direction > 0)
            FlopTrack++;
        else if (FlopTrack > 0)
            FlopTrack--;
    }
    delay_execution(STEPTIME,TypeOneDone);
}

//----------------------------------------------------------------------
// convert side (drive), track, sector, to LSN.  The floppy controller
// uses CHS addressing while hard drives, and the SDC, use LBA addressing.
//----------------------------------------------------------------------
unsigned int FloppyLSN(
        unsigned int drive,   // 0 or 1
        unsigned int track,   // 0 to num tracks
        unsigned int side,    // 0 or 1
        unsigned int sector   // 1 to 18
    )
{
    if (gCocoDisk[drive].doublesided)
        //return (track * 2 + side) * 18 + sector;
        return (track * 2 + side) * 18 + (sector - 1);
    else
        //return track * 18 + sector;
        return track * 18 + sector - 1;
}

//----------------------------------------------------------------------
// Start read sector or read address. The disk is not read until the
// first data byte is wanted because OS9 drivers select the side after
// they write the command.
//----------------------------------------------------------------------
void FloppyStartRead()
{
    FlopStatus = FLP_BUSY | FLP_DATAREQ;
}

//----------------------------------------------------------------------
// Load sector into the read buffer. If it can not be read end the
// command and return false.
//----------------------------------------------------------------------
bool FloppyLoadSector()
{
    // Only drives 0 and 1 exist
    if (FlopDrive > 1 || gCocoDisk[FlopDrive].hFile == INVALID_HANDLE_VALUE
            || FlopSector < 1 || FlopSector > gCocoDisk[FlopDrive].tracksectors
            || (FlopSide && !gCocoDisk[FlopDrive].doublesided)) {
        DLOG("FloppyLoadSector not found dr:%d si:%d t:%d s:%d\n",
            FlopDrive,FlopSide,FlopTrack,FlopSector);
        CommandFail(FLP_RNF);
        return false;
    }

    auto lsn = FloppyLSN(FlopDrive,FlopTrack,FlopSide,FlopSector);

    LOG_STAMPED(hsync_clock,"floppy Read dr:%d si:%d t:%d s:%d lsn:%u",
        FlopDrive,FlopSide,FlopTrack,FlopSector,lsn);

    // Update status line FIXME move to SDC
    // UpdateStatusLine(gLoadedBank,FlopDrive,lsn);

    // Seek the sector
    if (!SDCSeekSector(FlopDrive,lsn)) {
        DLOG("FloppyLoadSector seek error %d %d\n",FlopDrive,lsn);
        CommandFail(FLP_RNF);
        return false;
    }

    // Load sector into the buffer
    auto hf = gCocoDisk[FlopDrive].hFile;
    DWORD len = 0;
    while (len < 256) {
        DWORD cnt = 0;
        if (!ReadFile(hf,FlopRdBuf+len,256-len,&cnt,NULL) || cnt < 1) {
            DLOG("FloppyLoadSector read error %d\n",FlopDrive);
            CommandFail(FLP_RNF);
            return false;
        }
        len += cnt;
    }
    FlopRdLen = len;
    return true;
}

//----------------------------------------------------------------------
// Load ID field of the sector now passing the head. CRC is not provided
//----------------------------------------------------------------------
void FloppyLoadAddress()
{
    if (FlopDrive > 1 || gCocoDisk[FlopDrive].hFile == INVALID_HANDLE_VALUE
            || (FlopSide && !gCocoDisk[FlopDrive].doublesided)) {
        CommandFail(FLP_RNF);
        return;
    }
    DWORD sectors = gCocoDisk[FlopDrive].tracksectors;
    FlopRdBuf[0] = FlopTrack;
    FlopRdBuf[1] = FlopSide;
    FlopRdBuf[2] = static_cast<unsigned char>(
        (hsync_clock % REVTIME) * sectors / REVTIME + 1);
    FlopRdBuf[3] = 1;   // 256 byte sectors
    FlopRdBuf[4] = 0;
    FlopRdBuf[5] = 0;
    FlopRdLen = 6;
}

//----------------------------------------------------------------------
// floppy read data
//----------------------------------------------------------------------
unsigned char FloppyReadByte()
{
    IOWaiter = 0;

    // First byte
    if (FlopRdLen == 0) {
        if (CurrentCmd == READADDRESS)
            FloppyLoadAddress();
        else
            FloppyLoadSector();
        if (FlopRdLen == 0) return 0;  // Failed
    }

    // Drivers that halt the CPU read until interrupted. On hardware the
    // halt holds off the read past the end until then.
    if (FlopRdPos >= FlopRdLen) {
        cancel_delayed_execution();
        CommandDone();
        return DataReg;
    }

    DataReg = FlopRdBuf[FlopRdPos++];

    // Drivers that count bytes do not read past the end, so finish without
    // it. This must not be before the last byte has been stored.
    if (FlopRdPos == FlopRdLen) {
        if (CurrentCmd == READADDRESS)
            FlopSector = FlopRdBuf[0];  // As the WD1773 does
        else
            FlopSector++;
        delay_execution(ENDTIME,CommandDone);
    }
    return DataReg;
}

//------------------------------------------------------------
// Code to delay function execution for count hsyncs follows
//------------------------------------------------------------
void delay_execution(int count, DelayedFunc func)
{
    if (count == 0) {
        func();
        return;
    }

    DelayedExec.active = true;
    DelayedExec.remaining_hsyncs = count;
    DelayedExec.func = func;
}

void cancel_delayed_execution()
{
    DelayedExec.active = false;
    DelayedExec.func = NULL;
}

//------------------------------------------------------------
// Ping occurs on hsync 
//------------------------------------------------------------
void PingFloppy(void)
{
    hsync_clock++;

    // time out command
    if (CurrentCmd != IDLE) {
        if (IOWaiter++ > LOSTTIME) { 
            LOG_STAMPED(hsync_clock,"floppy TIMEOUT %d",CurrentCmd);
            cancel_delayed_execution();
            CommandFail(FLP_DATALOST);
        }
    }

    if (!DelayedExec.active) return;
    if (--DelayedExec.remaining_hsyncs > 0) return;
    DelayedFunc func = DelayedExec.func;
    DelayedExec.active = false;
    DelayedExec.func = NULL;
    func();
}

