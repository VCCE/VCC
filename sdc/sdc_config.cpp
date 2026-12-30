//#define USE_LOGGING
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

#include "sdc.h"

// Window handles
static HWND gVccWindow = nullptr;
static HWND hSDCardBox = nullptr;
static HWND hStartBankBox = nullptr;

HWND hConfigureDlg = nullptr;

static int EDBOXES[8] = {ID_TEXT0,ID_TEXT1,ID_TEXT2,ID_TEXT3,
                         ID_TEXT4,ID_TEXT5,ID_TEXT6,ID_TEXT7};
static int UPDBTNS[8] = {ID_UPDATE0,ID_UPDATE1,ID_UPDATE2,ID_UPDATE3,
                         ID_UPDATE4,ID_UPDATE5,ID_UPDATE6,ID_UPDATE7};

namespace utl = ::VCC::Util;
utl::settings* gpSettings = nullptr;
utl::settings& Setting();

//------------------------------------------------------------
// Define and init method to read or write settings
//------------------------------------------------------------

utl::settings& Setting()
{
	return *gpSettings;
}

void InitSettings(std::string configuration_path)
{
	gpSettings = new VCC::Util::settings(configuration_path);
}

//------------------------------------------------------------
// Get SDC settings from ini file
//------------------------------------------------------------

void LoadConfig()
{

    gRomPath = Setting().read("DefaultPaths", "RomPath", "");
    gSDRoot  = Setting().read("SDC", "SDCardPath", "");
    utl::FixDirSlashes(gSDRoot);

    DLOG("LoadConfig gRomPath %s\n",gRomPath.c_str());
    DLOG("LoadConfig gSDRoot %s\n",gSDRoot.c_str());

    // TODO: Validate root

    for (int i=0;i<8;i++) {
        std::string tmp = "FlashFile_" + std::to_string(i);
        std::string fullname = Setting().read("SDC", tmp, "");
        std::string name = VCC::Util::StripModPath(fullname);
        VCC::Util::copy_to_char(name,FlashFile[i],MAX_PATH);
    }

    ClockEnable = Setting().read("SDC","ClockEnable",1);
    gStartupBank = Setting().read("SDC","StartupBank",0);
}

//------------------------------------------------------------
// Save config to ini file
//------------------------------------------------------------
bool SaveConfig(HWND hDlg)
{
    Setting().write("DefaultPaths","RomPath",gRomPath);

    for (int i=0;i<8;i++) {
        std::string tmp = "FlashFile_" + std::to_string(i);
        Setting().write("SDC", tmp, FlashFile[i]);
    }

    if (SendDlgItemMessage(hDlg,IDC_CLOCK,BM_GETCHECK,0,0)) {
        Setting().write("SDC","ClockEnable","1");
    } else {
        Setting().write("SDC","ClockEnable","0");
    }

    gStartupBank &= 7;
    Setting().write("SDC","StartupBank",std::to_string(gStartupBank));

    // SDroot
    char path[MAX_PATH];
    GetDlgItemText(hConfigureDlg, ID_SD_BOX, path, sizeof(path));
    std::string tmp = path;

    utl::FixDirSlashes(tmp);
    if (!utl::IsDirectory(tmp))
        MessageBox (gVccWindow,"Bad SD Card Path","Warning",0);

    else if (tmp != gSDRoot) {
        gSDRoot = tmp;
        Setting().write("SDC","SDCardPath",gSDRoot);
        UnloadDisk(0);
        UnloadDisk(1);
        SendHardReset(gVccWindow);
    }
    return true;
}

//------------------------------------------------------------
// Make filename string fit edit box
//------------------------------------------------------------
void FitEditTextPath(HWND hDlg, int ID, const std::string& path)
{
    HDC c;
    HWND h;
    RECT r;

    if ((c = GetDC(hDlg)) == NULL) return;
    if ((h = GetDlgItem(hDlg, ID)) == NULL) return;

    GetClientRect(h, &r);
    std::string p = path;
    p.resize(MAX_PATH);
    PathCompactPathA(c, p.data(), r.right);
    utl::FixDirSlashes(p);
    SetWindowTextA(h, p.c_str());
    ReleaseDC(hDlg, c);
}

//------------------------------------------------------------
// Init flash box
//------------------------------------------------------------
void InitFlashBoxes()
{
    for (int idx=0; idx<8; idx++) {
        FitEditTextPath(hConfigureDlg,EDBOXES[idx],FlashFile[idx]);
        HWND h = GetDlgItem(hConfigureDlg,UPDBTNS[idx]);
        if (*FlashFile[idx] == '\0') {
            SetWindowText(h,">");
        } else {
            SetWindowText(h,"X");
        }
    }
}

//------------------------------------------------------------
// Init SD card directory select box
//------------------------------------------------------------

void InitCardBox()
{
    hSDCardBox = GetDlgItem(hConfigureDlg,ID_SD_BOX);
    SendMessage(hSDCardBox, WM_SETTEXT, 0, (LPARAM) gSDRoot.c_str());
}

//------------------------------------------------------------
// Modify and or Update flash box item
//------------------------------------------------------------

void UpdateFlashItem(int index)
{
    if ((index < 0) | (index > 7)) return;

    if (*FlashFile[index] != '\0') {
        *FlashFile[index] = '\0';
    } else {
        char title[64];
        snprintf(title,64,"Load Flash Bank %d",index);
        FileDialog dlg;
        dlg.setDefExt("rom");
        dlg.setFilter("Rom File\0*.rom\0All Files\0*.*\0\0");
        dlg.setTitle(title);
        dlg.setInitialDir(gRomPath.c_str());
        if (dlg.show(0,hConfigureDlg)) {
            std::string fullname = dlg.getpath();
            std::string name = VCC::Util::StripModPath(fullname);
            VCC::Util::copy_to_char(name,FlashFile[index],MAX_PATH);
            gRomPath = utl::GetDirectoryPart(fullname);
        }
    }
    InitFlashBoxes();

    // Save path to ini file
    char txt[32];
    sprintf(txt,"FlashFile_%d",index);
    Setting().write("SDC",txt,FlashFile[index]);
}

//-------------------------------------------------------------
// Return items for cartridge menu. Called for each item
//-------------------------------------------------------------
bool get_menu_item(menu_item_entry* item, size_t index)
{
    if (!item) return false;
    if (index == 0) {
        SdcMenu.clear();
        SdcMenu.add("", 0, MIT_Seperator);
        SdcMenu.add("SDC Drive 0",0,MIT_Head);

        std::string tmp = gCocoDisk[0].name;
        if (tmp.empty()) {
            tmp = "empty";
        } else if (gFileList.nextload_flag) {
            tmp = tmp + " (load next)";
        } else {
            tmp = tmp + " (no next)";
        }
        SdcMenu.add(tmp, ControlId(11),MIT_Slave);

        SdcMenu.add("SDC Config", ControlId(10), MIT_StandAlone);
    }
    return SdcMenu.copy_item(*item, index);
}

//------------------------------------------------------------
// Dialog to select SD card path
//------------------------------------------------------------
void SelectCardBox()
{
    FileDialog dlg;
    bool result;
    dlg.setInitialDir(utl::GetDirectoryPart(gSDRoot));

#ifdef _LEGACY_VCC
    dlg.setTitle("Set SD card directory by selecting a file");
    result = dlg.show(0,hConfigureDlg);
    if (result) {
        std::string file = dlg.getpath();
        std::string dir = utl::GetDirectoryPart(file);
        SendMessage(hSDCardBox, WM_SETTEXT, 0, (LPARAM)dir.c_str());
    }
#else
    dlg.setTitle("Select SD card directory");
    result = dlg.show_folder(hConfigureDlg);
    if (result) {
        std::string dir = dlg.getpath();
        SendMessage(hSDCardBox, WM_SETTEXT, 0, (LPARAM)dir.c_str());
    }
#endif

}

//------------------------------------------------------------
// Configure the SDC
//------------------------------------------------------------
LRESULT CALLBACK
SDC_Configure(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam)
{
    static std::string tmproot;

    switch (message) {
    case WM_CLOSE:
        DestroyWindow(hDlg);
        hConfigureDlg=nullptr;
        return TRUE;
        break;
    case WM_INITDIALOG:
        tmproot = gSDRoot;
        hConfigureDlg=hDlg;
        CenterDialog(hDlg);
        InitFlashBoxes();
        InitCardBox();
        SendDlgItemMessage(hDlg,IDC_CLOCK,BM_SETCHECK,ClockEnable,0);
        hStartBankBox = GetDlgItem(hDlg,ID_STARTUP_BANK);
        char tmp[4];
        snprintf(tmp,4,"%d",(gStartupBank & 7));
        SetWindowText(hStartBankBox,tmp);
        break;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_SD_SELECT:
            SelectCardBox();
            break;
        case ID_SD_BOX:
            if (HIWORD(wParam) == EN_CHANGE) {
                char tmp[MAX_PATH];
                GetWindowText(hSDCardBox,tmp,MAX_PATH);
                if (*tmp != '\0') {
                    gCurDir = tmp;
                    utl::FixDirSlashes(gCurDir);
                }
            }
            return TRUE;
        case ID_UPDATE0:
            UpdateFlashItem(0);
            return TRUE;
        case ID_UPDATE1:
            UpdateFlashItem(1);
            return TRUE;
        case ID_UPDATE2:
            UpdateFlashItem(2);
            return TRUE;
        case ID_UPDATE3:
            UpdateFlashItem(3);
            return TRUE;
        case ID_UPDATE4:
            UpdateFlashItem(4);
            return TRUE;
        case ID_UPDATE5:
            UpdateFlashItem(5);
            return TRUE;
        case ID_UPDATE6:
            UpdateFlashItem(6);
            return TRUE;
        case ID_UPDATE7:
            UpdateFlashItem(7);
            return TRUE;
        case ID_STARTUP_BANK:
            if (HIWORD(wParam) == EN_CHANGE) {
                char tmp[4];
                GetWindowText(hStartBankBox,tmp,4);
                gStartupBank = atoi(tmp);// & 7;
                if (gStartupBank > 7) {
                    gStartupBank &= 7;
                    char tmp[4];
                    snprintf(tmp,4,"%d",gStartupBank);
                    SetWindowText(hStartBankBox,tmp);
                }
            }
            break;

        case IDOK:
            SaveConfig(hDlg);
            DestroyWindow(hDlg);
            hConfigureDlg=nullptr;
            // If SDRoot is changed reset CurDir
            if (tmproot != gSDRoot) {
                DLOG("Configure SDRoot changed to %s\n", gSDRoot.c_str());
                gCurDir = "";
            }
            break;
        }
    }
    return 0;
}

