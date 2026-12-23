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

    Debug Server DAP - Craig Allsop 2026
*/

#include "SourceMgr.h"
#include "StringUtils.h"
#include "Json.h"
#include "CommandLine.h"

#include <algorithm>
#include <stdexcept>
#include <fstream>
#include <string>
#include <sstream>
#include <vector>
#include <assert.h>

#include <Windows.h>

namespace VCC
{
    namespace
    {
        // file limit
        constexpr auto fileIdBits = 16;
        constexpr auto fileIdMask = (1 << fileIdBits) - 1;

        static char tmp[65536];
        auto logdebug = [](const char* fmt, auto ...args)
        {
            if (CmdArg.DapLogging == 0) return;
            int n = std::snprintf(tmp, sizeof(tmp), fmt, args...);
            if (n > 0) OutputDebugString(tmp);
        };
    }

    SourceMgr::SourceMgr()
    {
        InsertSymbol("<SWI3>", Address{ 0x7feee }, 0);
        InsertSymbol("<SWI2>", Address{ 0x7fef1 }, 0);
        InsertSymbol("<FIRQ>", Address{ 0x7fef4 }, 0);
        InsertSymbol("<IRQ>", Address{ 0x7fef7 }, 0);
        InsertSymbol("<SWI>", Address{ 0x7fefa }, 0);
        InsertSymbol("<NMI>", Address{ 0x7fefd }, 0);
        InsertSymbol("<RESET>", Address{ 0x78c1b }, 0);
    }

    SourceMgr::String SourceMgr::mEmptyString{};
    SourceMgr::Symbol SourceMgr::mEmptySymbol{};

    //////////////////////////////////////////////////////////////////////////

    SourceMgr::FileId SourceMgr::InsertFile(const StringView& fileName, bool create)
    {
        auto found = std::find(mFiles.begin(), mFiles.end(), fileName);
        if (found != mFiles.end())
            return FileId((uint16_t)std::distance(mFiles.begin(), found));

        if (create)
        {
            mFiles.push_back(String(fileName));
            auto id = mFiles.size() - 1;
            auto idn = (FileId::Type)(id);
            if (id != idn || id >= fileIdMask) throw std::runtime_error("Too many includes");
            return FileId(idn);
        }
        return nfile;
    };

    //////////////////////////////////////////////////////////////////////////

    SourceMgr::FileId SourceMgr::SourceFileId(const String& fileName)
    {
        auto split = JoinPath(SplitPath(fileName));
        auto file = InsertFile(split);
        return file;
    }

    //////////////////////////////////////////////////////////////////////////

    const SourceMgr::Symbol& SourceMgr::SymbolAt(Address address, bool nonLocal)
    {
        auto found = std::upper_bound(mSymbols.begin(), mSymbols.end(), address, [](auto& a, auto& b) { return a < b.mAddr; });
        if (found == mSymbols.begin())
            return mEmptySymbol;
        found--;
        auto isLocal = [](const char* s) { return strchr(s, '@') || *s == '.'; };
        while (found != mSymbols.begin() && nonLocal && isLocal(found->mName.c_str()))
            --found;
        return *found;
    }

    //////////////////////////////////////////////////////////////////////////

    const SourceMgr::Symbol& SourceMgr::SymbolInfo(const String& symbol)
    {
        auto found = mSymbolTable.find(symbol);
        if (found == mSymbolTable.end())
            return mEmptySymbol;
        return *(found->second);
    }

    //////////////////////////////////////////////////////////////////////////

    SourceMgr::Address SourceMgr::SymbolAddress(const String& symbol)
    {
        auto found = mSymbolTable.find(symbol);
        if (found == mSymbolTable.end())
            return naddress;
        return found->second->mAddr;
    }

    //////////////////////////////////////////////////////////////////////////

    const SourceMgr::String& SourceMgr::SourceFileId(FileId fileId)
    {
        return mFiles.at(fileId);
    }

    //////////////////////////////////////////////////////////////////////////

    void SourceMgr::LoadSource(const String& fileName, const String& sourcePath)
    {
        auto dot = fileName.find_last_of('.');
        auto ext = fileName.substr(dot);
        if (ext == ".json")
            LoadSymbolSource(fileName, sourcePath);
        else
            LoadLwasmSource(fileName, sourcePath);
        PostProcess();
    }

    //////////////////////////////////////////////////////////////////////////

    void SourceMgr::PostProcess()
    {
        std::sort(mSymbols.begin(), mSymbols.end(), [](auto& a, auto& b) { return a.mAddr < b.mAddr; });
        std::sort(mInstructions.begin(), mInstructions.end(), [](auto& a, auto& b) { return a.mAddr < b.mAddr; });
        // aliased name lookup
        for (auto& s : mSymbols) mSymbolTable[s.mName] = &s;
    }

    //////////////////////////////////////////////////////////////////////////
    // Loads the .lst format from lwasm
    //
    void SourceMgr::LoadLwasmSource(const String& fileName, const String& sourcePath)
    {
        auto lines = LoadTextFile(fileName);
        LoadLwasmSource(fileName, lines, sourcePath);
    }

    //////////////////////////////////////////////////////////////////////////

    void SourceMgr::LoadLwasmSource(const String& fileName, const Vector<String>& lines, const String& sourcePath)
    {
        using SV = StringView;

        // lwasm .lst format
        auto constexpr COL_OPCODES = 5;
        auto constexpr COL_FNAME = 22 + 1;
        auto constexpr COL_LINENO = 42;

        // start at 56, may increase
        int codeCol = 56;
        bool opt = false;
        LineId currentLine{};
        FileId currentFile{};
        String currentPath{};
        LineId lastLine{};
        FileId currentSourceFile{};
        String currentSourcePath{};
        LineId currentSourceLine{};
        Vector<Pair<String, String>> pathStack;

        // mmu state
        size_t mmu[16];
        for (size_t i = 0; i < 8; ++i)
        {
            mmu[i] = 0x38 + i;
            mmu[i + 8] = 0x38 + i;
        }

        // helpers
        auto ws = [](char c) { return c == ' ' || c == '\t'; };
        auto eol = [](char c) { return c == '\r' || c == '\n'; };
        auto hex = [](char c) { return isdigit(c) || (c >= 'A' && c <= 'F'); };
        auto nibble = [](char c) { return isdigit(c) ? (c - '0') : (c - 'A' + 10); };
        //auto startsWith = [](const SV& sv, const char* s) { return sv.rfind(s, 0) == 0; };
        //auto skipWs = [&](const SV& text) { SV sv(text); while (sv.size() && ws(sv[0])) sv.remove_prefix(1); return sv; };
        auto trimWs = [](const SV& text) { return TrimWs(text); };

        auto isFcb = [](const char* s) { return strcmp(s, "fcb") == 0 || strcmp(s, ".db") == 0 || strcmp(s, ".byte") == 0; };
        auto isFdb = [](const char* s) { return strcmp(s, "fdb") == 0 || strcmp(s, ".dw") == 0 || strcmp(s, ".word") == 0; };
        auto isFqb = [](const char* s) { return strcmp(s, "fqb") == 0 || strcmp(s, ".quad") == 0 || strcmp(s, ".4byte") == 0; };
        auto isFcc = [](const char* s) { return strcmp(s, "fcc") == 0 || strcmp(s, ".ascii") == 0 || strcmp(s, ".str") == 0; };
        auto isFcn = [](const char* s) { return strcmp(s, "fcn") == 0 || strcmp(s, ".asciz") == 0 || strcmp(s, ".strz") == 0; };
        auto isFcs = [](const char* s) { return strcmp(s, "fcs") == 0 || strcmp(s, ".ascis") == 0 || strcmp(s, ".strs") == 0; };
        auto isIncl = [](const char* s) { return strcmp(s, "include") == 0 || strcmp(s, "use") == 0; };

        // return byte
        auto fromHex = [&](const SV& hex)
        {
            return ((unsigned)nibble(hex[0]) << 4) | nibble(hex[1]);
        };

        // parse address follows
        auto parseAddress = [&](const SV& line)
        {
            if (line.size() < 4) return naddress;
            if (!hex(line[0])) return naddress;
            if (!hex(line[1])) return naddress;
            if (!hex(line[2])) return naddress;
            if (!hex(line[3])) return naddress;
            return Address{ (fromHex(line) << 8) | fromHex(line.substr(2)) };
        };

        // parse an address at start followed by space
        auto parseAddressSpace = [&](const SV& line)
        {
            auto address = parseAddress(line);
            if (address == naddress) return naddress;

            // check for space following (to skip 's')
            if (line[4] != ' ')
                return naddress;

            // hw register?
            if (address >= 0xFF90) return address;

            // return real address
            auto page = address >> 13;
            return Address{ (uint32_t)((address & 0x1FFF) + (mmu[page] << 13)) };
        };

        // read string until ws, starting at pos
        auto parseStringAt = [&](const SV& line, size_t pos)
        {
            SV sv(line);
            sv.remove_prefix(std::min(pos, sv.size()));
            size_t i = 0;
            while (i < sv.size() && !ws(sv[i]) && !eol(sv[i])) ++i;
            return sv.substr(0, i);
        };

        // read symbol
        auto parseSymbol = [&](auto& line) { return parseStringAt(line, codeCol); };
        auto parseOpcodes = [&](auto& line) { return parseStringAt(line, COL_OPCODES); };

        auto parseInstruction = [&](auto& line)
        {
            SV sv(line);
            sv.remove_prefix(std::min((size_t)codeCol, sv.size()));
            while (sv.size() && sv.front() != ' ') sv.remove_prefix(1);
            sv = trimWs(sv);
            return parseStringAt(sv, 0);
        };

        // read the file inside ()
        auto parseFile = [&](const SV& line)
        {
            SV sv(line);
            sv.remove_prefix(std::min((size_t)COL_FNAME, sv.size()));
            auto close = sv.find_first_of(')');
            if (close == SV::npos) return StringView{};
            return trimWs(sv.substr(0, close));
        };

        // just parse number at str
        auto parseNumber = [&](const SV& str)
        {
            auto space = str.find_first_of(' ');
            if (space == SV::npos) space = str.size();
            auto num = str.substr(0, space);
            return (LineId)(uint16_t)ParseInt(num);
        };

        // read the line number after :
        auto parseLineNumber = [=](const SV& line)
        {
            SV sv(line);
            sv.remove_prefix(COL_LINENO);
            return parseNumber(sv);
        };

        // read the line number after #line
        auto parsePpLine = [&](const SV& line)
        {
            SV sv(line);
            sv.remove_prefix(std::min((size_t)codeCol + 6, sv.size()));
            return parseNumber(sv);
        };

        // just skip next symbol
        auto skipSymbol = [&](const SV& text)
        {
            SV sv(text);
            auto sym = parseStringAt(sv, 0);
            sv.remove_prefix(sym.length());
            return trimWs(sv);
        };

        // read the preprocessor file after #line num <file>
        auto parsePpFile = [&](const SV& line)
        {
            SV sv(line);
            sv.remove_prefix(codeCol + 6); // skip #line
            sv = skipSymbol(sv); // skip num
            auto fn = parseStringAt(sv, 0);
            if (!fn.length()) return fn;
            return fn.substr(1, fn.length() - 2); // strip quotes
        };

        auto isComment = [&](const SV& line)
        {
            SV sv(line);
            sv.remove_prefix(std::min((size_t)codeCol, sv.size()));
            sv = trimWs(sv);
            return !sv.size() || sv.front() == '*' || sv.front() == ';';
        };

        auto parseStrLen = [&](const SV& line)
        {
            return 0;
        };

        mPath = SplitPath(fileName);
        currentPath = JoinPath(mPath);
        mPath.pop_back();

        // establish base path
        mBasePath = JoinPath(mPath);

        if (sourcePath.length() > 0)
        {
            // override base path with new source path
            mBasePath = JoinPath(SplitPath(sourcePath));
        }

        auto basePath = mBasePath;
        auto sourceBasePath = mBasePath;

        // push current to stack
        auto push = [&](const String& path)
        {
            logdebug("%*s push path: %s\n", pathStack.size() * 2, "", path.c_str());
            pathStack.push_back({ path, basePath });
        };

        // pop stack to current
        auto pop = [&]()
        {
            logdebug("%*s pop path: %s\n", pathStack.size() * 2, "", currentPath.c_str());
            auto [path, base] = *pathStack.rbegin();
            currentPath = path;
            basePath = base;
            currentFile = InsertFile(currentPath, false);
            pathStack.pop_back();
            logdebug("%*s new path: %s\n", pathStack.size() * 2, "", currentPath.c_str());
        };

        bool first = true;
        bool useSourceLines = false;
        int inMacro = 0;
        for (auto& raw : lines)
        {
            SV textLine(raw);

            // skip over comment lines
            if (isComment(textLine))
            {
                lastLine = (LineId)(lastLine + 1);
                currentSourceLine = (LineId)(currentSourceLine + 1);
                continue;
            }

            auto address = parseAddressSpace(textLine);
            auto symbol = String(trimWs(parseSymbol(textLine)));

            // read filename and check it still matches, if not then
            // must have reached end of file so pop current off stack
            auto fileStr = parseFile(textLine);
            auto isMacro = fileStr.find_first_of('.') == String::npos;

            // remove any dots and slash at beginning 
            auto fileStrClean(fileStr);
            while (fileStrClean.size() > 1 && fileStrClean[0] == '.' || fileStrClean[0] == '/' || fileStrClean[0] == '\\')
                fileStrClean.remove_prefix(1);

            if (isMacro)
            {
                lastLine = LineId(lastLine - 1);
            }

            if (first)
            {
                auto newPath = SplitPath(String(fileStr));
                currentPath = JoinPath(basePath, newPath);
                currentFile = InsertFile(currentPath, true);
                first = false;
                auto split = SplitPath(currentPath);
                split.pop_back();
                basePath = JoinPath(split);
                push(currentPath);
            }
            // is a file (not macro)
            else if (fileStrClean.length() > 0 && !isMacro)
            {
                while (true)
                {
                    // if cleaned name doesn't match, pop file stack
                    auto fileMatch = currentPath.rfind(fileStrClean);
                    if (fileMatch != String::npos) break;
                    pop();
                    lastLine = parseLineNumber(textLine);
                }
            }

            auto instr = trimWs(parseInstruction(textLine));
            auto instrLwr = ToLower(String(instr));

            if (instrLwr == "macro")
            {
                isMacro = true;
                ++inMacro;
                logdebug("macro begin %d\n", inMacro);
            }
            else if (instrLwr == "endm")
            {
                logdebug("macro end %d\n", inMacro);
                --inMacro;
            }

            if (!opt && !inMacro)
            {
                if (instrLwr == "opt")
                {
                    // if timings then add the new column
                    auto pos = textLine.find(instr);
                    auto remain = textLine.substr(pos);
                    if (remain.find("ct"))
                    {
                        // because gcc can't handle one
                        logdebug("%s\n", "opt timings");
                        codeCol += 8;
                        opt = true;
                    }
                }
            }

            if (instrLwr == "equ")
            {
                address = parseAddressSpace(textLine.substr(5));
            }

            if (isIncl(instrLwr.c_str()))
            {
                // follow include
                auto pos = textLine.find(instr);
                auto remain = textLine.substr(pos);
                auto arg = parseStringAt(remain, 8);
                auto newFile = SplitPath(String(arg));
                push(currentPath);
                currentPath = JoinPath(basePath, newFile);
                currentFile = InsertFile(currentPath, true);
                newFile.pop_back();
                basePath = JoinPath(basePath, newFile);
                logdebug("%*sincl path: %s\n", pathStack.size() * 2, "", currentPath.c_str());
                lastLine = LineId(1);
                useSourceLines = false;

                // skip to next line
                continue;
            }

            if (symbol == "#line")
            {
                // if found a source line, use this
                useSourceLines = true;
                auto ppLineNo = parsePpLine(textLine);
                auto ppFileStr = parsePpFile(textLine);

                // if file switch, otherwise same file
                if (ppFileStr.length() > 0)
                {
                    auto newFile = SplitPath(String(ppFileStr));
                    currentSourcePath = JoinPath(sourceBasePath, newFile);
                    currentSourceFile = InsertFile(currentSourcePath, true);
                }
                currentSourceLine = ppLineNo;

                // skip to next line
                continue;
            }

            // fetch address for line
            if (address != naddress)
            {
                // symbol at this address record it
                if (symbol.length() > 0 && !isMacro)
                {
                    int size = 0;
                    if (instr.length() > 0)
                    {
                        auto pos = textLine.find(instr);
                        if (pos != StringView::npos)
                        {
                            auto remain = trimWs(textLine.substr(pos + 1));
                            if (isFcb(instrLwr.c_str())) size = 1;
                            else if (isFdb(instrLwr.c_str())) size = 2;
                            else if (isFqb(instrLwr.c_str())) size = 4;
                            else if (isFcc(instrLwr.c_str())) size = parseStrLen(remain);
                            else if (isFcn(instrLwr.c_str())) size = parseStrLen(remain);
                            else if (isFcs(instrLwr.c_str())) size = parseStrLen(remain);
                        }
                    }

                    InsertSymbol(symbol, address, size);
                }

                auto opcodes = parseOpcodes(textLine);

                // handle mmu write
                if (address >= 0xFFA0 && address <= 0xFFAF)
                {
                    while (opcodes.length() > 0)
                    {
                        auto value = fromHex(opcodes.substr(0, 2));
                        opcodes.remove_prefix(2);
                        mmu[address - 0xFFA0] = value;
                        logdebug("mmu: %04X - %02X\n", address, value);
                    }
                    continue;
                }

                // has opcodes at this address, record the line
                if (opcodes.length() > 0)
                {
                    if (useSourceLines)
                        InsertLine(address, currentSourceFile, currentSourceLine);
                    else if (isMacro)
                        InsertLine(address, currentFile, lastLine);
                    else
                    {
                        auto lineNo = parseLineNumber(textLine);
                        InsertLine(address, currentFile, lineNo);
                        lastLine = lineNo;
                    }
                }
            }

            lastLine = (LineId)(lastLine + 1);
            currentSourceLine = (LineId)(currentSourceLine + 1);
        }
    }

    //////////////////////////////////////////////////////////////////////////

    SourceMgr::FileLineKey SourceMgr::MakeKey(FileId file, LineId line)
    {
        return FileLineKey{ ((size_t)file << (32 - fileIdBits)) | (size_t)line };
    }

    //////////////////////////////////////////////////////////////////////////

    void SourceMgr::InsertLine(Address address, FileId file, LineId line)
    {
        mInstructions.push_back({ address, line, file });
        FileLineKey key = MakeKey(file, line);
        mLineToAddr[key] = address;
        logdebug("line: %06x %s(%d)\n", (Address::Type)address, mFiles[file].c_str(), (LineId::Type)line);
    }

    //////////////////////////////////////////////////////////////////////////

    void SourceMgr::InsertSymbol(const StringView& symbol, Address address, int size)
    {
        StringView sv(symbol);
        while (sv.back() == ':') sv.remove_suffix(1);
        String sym(sv);
        mSymbols.push_back({ sym, address, (uint16_t)size });
        logdebug("symbol: %06X %s\n", (Address::Type)address, sym.c_str());
    }

    //////////////////////////////////////////////////////////////////////////

    SourceMgr::Pair<SourceMgr::FileId, SourceMgr::LineId> SourceMgr::AddressToSource(Address address)
    {
        auto it = std::upper_bound(mInstructions.begin(), mInstructions.end(), address,
            [](Address addr, const Instr& o) { return addr < o.mAddr; });
        if (it != mInstructions.begin()) --it;
        if (it == mInstructions.end()) return { nfile, nline };
        const auto& o = *it;
        return { o.mFile, o.mLine };
    }

    //////////////////////////////////////////////////////////////////////////

    SourceMgr::Address SourceMgr::SourceToAddress(const String& fileName, LineId line, int maxLines)
    {
        auto split = JoinPath(SplitPath(fileName));
        auto file = InsertFile(split);
        if (file == nfile) return naddress;
        return SourceToAddress(file, line, maxLines);
    }

    //////////////////////////////////////////////////////////////////////////

    SourceMgr::Address SourceMgr::NextSourceToAddress(FileId file, LineId line)
    {
        auto key = MakeKey(file, line);

        auto it = mLineToAddr.find(key);
        if (it == mLineToAddr.end()) return naddress;

        // walk to next
        ++it;
        if (it == mLineToAddr.end()) return naddress;

        return it->second;
    }

    //////////////////////////////////////////////////////////////////////////

    SourceMgr::Address SourceMgr::SourceToAddress(FileId file, LineId line, int maxLines)
    {
        auto key = MakeKey(file, line);

        auto search = [&](FileLineKey key)
        {
            auto it = mLineToAddr.find(key);
            if (it != mLineToAddr.end())
                return it->second;
            return naddress;
        };

        auto found = search(key);
        if (found != naddress) return found;

        for (int d = 1; d <= maxLines; ++d)
        {
            key = MakeKey(file, LineId(line + d));
            auto found = search(key);
            if (found != naddress) return found;
        }

        for (int d = 1; d <= maxLines && (int)line >= d; ++d)
        {
            key = MakeKey(file, LineId(line - d));
            auto found = search(key);
            if (found != naddress) return found;
        }

        return naddress;
    }

    //////////////////////////////////////////////////////////////////////////

    // c++17 (remove c++20)
    #define starts_with _Starts_with 

    void SourceMgr::DumpSymbolFile(const StringView& path)
    {
        auto raw = DumpSymbolFile();

        String p(path);
        if (p.find_first_of('/') == String::npos && p.find_first_of('\\') == String::npos)
        {
            // put in base path if no path found
            p = JoinPath(mBasePath, SplitPath(p));
        }

        std::ofstream file(p);
        if (!file) return;
        file << raw;
        file.close();
    }

    //////////////////////////////////////////////////////////////////////////

    SourceMgr::String SourceMgr::DumpSymbolFile()
    {
        Json symbolFile;
        symbolFile["ver"] = 1;
        auto& files = symbolFile["files"].AsArray();
        auto& symbols = symbolFile["symbols"].AsArray();
        auto& instructions = symbolFile["instructions"].AsArray();

        int length = mBasePath.length();
        for (auto& f : mFiles)
        {
            // remove base path
            StringView v(f);
            if (v._Starts_with(mBasePath)) v.remove_prefix(length);
            if (v.size() && v.front() == '/') v.remove_prefix(1);
            files.push_back(Json(v));
        }

        for (auto& sym : mSymbols)
        {
            // skip internal symbol
            if (sym.mName.front() == '<' && sym.mName.back() == '>') continue;

            if (sym.mSize)
            {
                symbols.push_back(Json::Object{
                    { "name", sym.mName },
                    { "addr", (long)sym.mAddr },
                    { "size", (long)sym.mSize }
                    });
            }
            else
            {
                symbols.push_back(Json::Object{
                    { "name", sym.mName },
                    { "addr", (long)sym.mAddr },
                    });
            }
        }

        for (auto& ins : mInstructions)
        {
            instructions.push_back(Json::Object{
                { "addr", (long)ins.mAddr },
                { "file", (long)ins.mFile },
                { "line", (long)ins.mLine }
                });
        }

        auto raw = symbolFile.ToString(Json::TS_NEWLINES | Json::TS_INDENT);
        return raw;
    }

    //////////////////////////////////////////////////////////////////////////

    void SourceMgr::LoadSymbolSource(const String& fileName, const String& sourcePath)
    {
        std::ifstream file(fileName, std::ios::binary);
        std::string raw(std::istreambuf_iterator<char>(file), {});
        auto json = Json::Parse(raw);
        LoadSymbolSource(fileName, json, sourcePath);
    }

    //////////////////////////////////////////////////////////////////////////

    void SourceMgr::LoadSymbolSource(const String& fileName, const Json& json, const String& sourcePath)
    {
        int ver = json["ver"].AsInt(1);
        auto& files = json["files"].AsArray();
        auto& symbols = json["symbols"].AsArray();
        auto& instructions = json["instructions"].AsArray();

        mPath = SplitPath(fileName);
        mPath.pop_back();

        // establish base path
        mBasePath = JoinPath(mPath);

        if (sourcePath.length() > 0)
        {
            // override base path with new source path
            mBasePath = JoinPath(SplitPath(sourcePath));
        }

        for (auto& f : files)
        {
            auto p = JoinPath(mBasePath, SplitPath(f.AsString()));
            mFiles.push_back(p);
        }

        for (auto& s : symbols)
        {
            auto& name = s["name"].AsString();
            auto addr = Address{ (Address::Type)s["addr"].AsLong() };
            auto size = s["size"].AsInt();
            InsertSymbol(name, addr, size);
        }

        for (auto& i : instructions)
        {
            auto address = Address{ (Address::Type)i["addr"].AsLong() };
            auto file = FileId{ (FileId::Type)i["file"].AsInt() };
            auto line = LineId{ (LineId::Type)i["line"].AsInt() };
            InsertLine(address, file, line);
        }
    }

    //////////////////////////////////////////////////////////////////////////

    const SourceMgr::FileList& SourceMgr::Files() const
    {
        return mFiles;
    }

    //////////////////////////////////////////////////////////////////////////

#if USE_DEBUG_TESTS
    const char* testText =
        "                      (        test1.asm):00001                 org     $4000\n"
        "4000 10CE8000         (        test1.asm):00002         start   lds     #$8000\n"
        "                      (        test1.asm):00003                 include ./sub/test2.asm\n"
        "4004 AD9FA000         (  ./sub/test2.asm):00001         func1   jsr     [$a000]\n"
        "4008 39               (  ./sub/test2.asm):00002                 rts\n"
        "                      (  ./sub/test2.asm):00003                 include inner/test3.asm \n"
        "                      (  inner/test3.asm):00001                 include ../../test1a.asm\n"
        "4009 AD9FA000         ( ../../test1a.asm):00001         outer   jsr     [$a000]\n"
        "400D 39               ( ../../test1a.asm):00002                 rts\n"
        "                      (  inner/test3.asm):00002         \n"
        "400E AD9FA000         (  inner/test3.asm):00003         func2   jsr     [$a000]\n"
        "4012 7E4009           (  inner/test3.asm):00004                 jmp     outer\n"
        "4015 39               (  inner/test3.asm):00005                 rts\n"
        "                      (  inner/test3.asm):00006         \n"
        "4016                  (  inner/test3.asm):00007         mac1    macro\n"
        "                      (  inner/test3.asm):00008                 lda     #$64\n"
        "                      (  inner/test3.asm):00009                 sta     >$400\n"
        "4016                  (  inner/test3.asm):00010         {1}     rmb     0\n"
        "                      (  inner/test3.asm):00011                 rts\n"
        "                      (  inner/test3.asm):00012                 endm\n"
        "                      (  inner/test3.asm):00013         \n"
        "                      (        test1.asm):00004                 opt     cc,cd,cs\n"
        "                      (        test1.asm):00005                 mac1\n"
        "4016 8664             (             mac1):00001 [2]             lda     #$64\n"
        "4018 B70400           (             mac1):00002 [5]             sta     >$400\n"
        "                      (             mac1):00003                 rmb     0\n"
        "401B 39               (             mac1):00004 [5]             rts\n"
        "                      (        test1.asm):00006                 opt     cc,ct\n"
        "                      (        test1.asm):00007                         mac1    create\n"
        "401C 8664             (             mac1):00001 [2]     2               lda     #$64\n"
        "401E B70400           (             mac1):00002 [5]     7               sta     >$400\n"
        "4021                  (             mac1):00003                 create  rmb     0\n"
        "4021 39               (             mac1):00004 [5]     12              rts\n"
        "4022 39               (        test1.asm):00008 [5]     17              rts\n"
        "     4023             (        test1.asm):00009                 final   equ     *\n"
        "                      (        test1.asm):00010                         org     $ffa2\n"
        "FFA2 10               (        test1.asm):00011                         fcb     $10\n"
        "                      (        test1.asm):00012                         org     $4000\n"
        "4000 00               (        test1.asm):00013                 data    fcb     0\n"
        "4001 0000             (        test1.asm):00014                 dataw   fdb     0\n"
        "4003 00000000         (        test1.asm):00015                 dataq   fqb     0\n"
        "4007 626C616820737472 (        test1.asm):00016                 str1    fcc     /blah string/\n"
        "     696E67\n"
        "4012 72616E646F6D00   (        test1.asm):00017                 str2    fcn     \"random\"\n"
        "4019 70696E656170706C (        test1.asm):00018                 str3    fcs     'pineapple'\n"
        "     E5\n"
        "                      (        test1.asm):00019                         org     $ffa2\n"
        "FFA2 3A               (        test1.asm):00020                         fcb     $3A\n"
        "                      (        test1.asm):00021                         org     final\n"
        "4023 00               (        test1.asm):00022                 last    fcb     0       \n"
        "                      (        test1.asm):00023                         end     start\n";

    bool TestSourceMgr()
    {
        auto getLines = [&]()
        {
            std::vector<std::string> lines;
            std::istringstream iss(testText);
            std::string line;

            while (std::getline(iss, line)) {
                lines.push_back(line);
            }
            return lines;
        };

        SourceMgr sm;

        // helpers
        auto addr = [&](auto n) { return sm.SymbolInfo(n).mAddr; };
        auto size = [&](auto n) { return sm.SymbolInfo(n).mSize; };
        auto file = [&](auto a) { return sm.AddressToSource(a).first; };
        auto line = [&](auto a) { return sm.AddressToSource(a).second; };
        auto next = [&](auto a) { return sm.NextSourceToAddress(file(a), line(a)); };
        auto match = [](auto& a, auto& b) { return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin()); };
        auto matchP = [](auto& a, auto& b, auto pred) { return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), pred); };
        auto symPair = [](const auto& a, const auto& b) { return a.first == b.first && *a.second == *b.second; };

        // load the test file
        sm.LoadLwasmSource("c:\\test.lst", getLines(), "/base");
        sm.PostProcess();
        auto raw = sm.DumpSymbolFile();

        // do complete round trip with new base
        SourceMgr sm2;
        sm2.LoadSymbolSource("C:\\test.json", Json::Parse(raw), "z:\\git\\coco");
        sm2.PostProcess();
        auto raw2 = sm.DumpSymbolFile();

        // expected files
        auto files = 
        {
            "/base/test1.asm",
            "/base/sub/test2.asm",
            "/base/sub/inner/test3.asm",
            "/base/test1a.asm"
        };

        auto files2 =
        {
            "z:/git/coco/test1.asm",
            "z:/git/coco/sub/test2.asm",
            "z:/git/coco/sub/inner/test3.asm",
            "z:/git/coco/test1a.asm"
        };

        auto start = addr("start");

        assert(sm.mBasePath == "/base");            // override captured
        assert(sm2.mBasePath == "z:/git/coco");     // override captured
        assert(sm.mPath.size() == 1);               // one path elem
        assert(sm.mSymbols.size() == 20);           // 20 symbols
        assert(sm.mSymbolTable.size() == 20);       // same in table
        assert(sm.mInstructions.size() == 23);      // 23 instruction lines
        assert(sm.mLineToAddr.size() == 19);        // 19 with addresses
        assert(match(sm.mFiles, files));            // right files parsed
        assert(match(sm2.mFiles, files2));          // new files matched
        assert(start == 0x74000);                   // start address
        assert(size("data") == 1);                  // verify data width
        assert(size("dataw") == 2);                 // word size
        assert(size("dataq") == 4);                 // dword (quad in assembly)
        assert(addr("str3") == 0x20019);            // check string address after mmu
        //todo: strings sizes
        assert(addr("final") == addr("last"));      // page load costs 0 & equ == fcb
        //assert(addr("create") == 0x74021);        // in macro symbol (todo)
        assert(addr("last") == 0x74023);            // last address
        assert(file(addr("outer")) == 3);           // outer is 4th file
        assert(line(addr("outer")) == 1);           // outer is 4th file
        assert(line(addr("outer")) == 1);           // outer is 4th file
        assert(line(next(start)) == 5);             // next address after start line 5
        assert(file(next(start)) == 0);             // next address after start in same file
        assert(addr("<FIRQ>") == 0x7fef4);          // address of firq vec
        assert(match(sm.mPath, sm2.mPath));                     // round trip symbols
        assert(match(sm.mSymbols, sm2.mSymbols));               // round trip symbols
        assert(matchP(sm.mSymbolTable, sm2.mSymbolTable, symPair)); // round trip symbols
        assert(match(sm.mInstructions, sm2.mInstructions));     // round trip instrs
        assert(match(sm.mLineToAddr, sm2.mLineToAddr));         // round trip lines
        assert(raw == raw2);                                    // json round trip

        //todo: remove {1} symbol
        //todo: check #line

        return true;
    }

    static bool gTestSourceMgr = TestSourceMgr();
#endif

}
