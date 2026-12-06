#include "ScriptCmds.h"
#include "Screenshot.h"
#include "DirectDrawInterface.h"

namespace VCC
{
    ScriptCmds gScript;

    ////////////////////////////////////////////////////////////////////////////

    bool ScriptCmds::Open(const String& fileName)
    {
        mFileName = fileName;
        mLines = LoadTextFile(fileName);
        return mLines.size() > 0;
    }

    ////////////////////////////////////////////////////////////////////////////

    void ScriptCmds::Run()
    {
        Resume();
        while (!mSuspended)
        {
            if (mPos >= mLines.size()) return;
            auto& line = mLines[mPos++];
            auto cmd = TrimWs(line);
            if (cmd.length() == 0) continue;
            if (cmd.front() == ';') continue;
            Execute(cmd);
        }
    }

    ////////////////////////////////////////////////////////////////////////////

    void ScriptCmds::Execute(SV line)
    {
        StringView sv(line);
        auto tokens = Tokenize(sv, ' ');
        auto command = tokens[0];
        tokens.erase(tokens.begin());
        auto found = mEnvironment.find(command);
        if (found == mEnvironment.end())
        {
            Error("command not found");
        }
        try
        {
            found->second(tokens);
        }
        catch (std::exception& e)
        {
            Error(e.what());
        }
    }

    ////////////////////////////////////////////////////////////////////////////

    ScriptCmds::String ScriptCmds::ParseString(SV arg)
    {
        if (arg.front() == '"' && arg.back() == '"')
            arg = arg.substr(1, arg.size() - 2);

        std::string out;
        out.reserve(arg.size());
        for (size_t i = 0; i < arg.size(); ++i)
        {
            if (i + 1 < arg.size() && arg[i] == '\\' )
            {
                ++i;
                switch (arg[i])
                {
                    case 'n':  out += '\n';  break;
                    case 'r':  out += '\r';  break;
                    case 't':  out += '\t';  break;
                    case '"':  out += '"';  break;
                    default:   out += arg[i]; break;
                }
            }
            else out += arg[i];
        }
        return out;
    }

    ////////////////////////////////////////////////////////////////////////////

    ScriptCmds::SV ScriptCmds::ParseStringView(SV arg)
    {
        if (arg.front() == '"' && arg.back() == '"')
            return arg.substr(1, arg.size() - 2);

        throw std::invalid_argument("argument not a string");
    }

    ////////////////////////////////////////////////////////////////////////////

    void ScriptCmds::Error(const char* msg)
    {
        char tmp[1024];
        int n = std::snprintf(tmp, sizeof(tmp), "%s(%d): error: %s\n", mFileName.c_str(), mPos, msg);
        if (n > 0) OutputDebugString(tmp);
    }

    ////////////////////////////////////////////////////////////////////////////

    void ScriptCmds::Suspend()
    {
        mSuspended = true;
    }

    ////////////////////////////////////////////////////////////////////////////

    void ScriptCmds::Resume()
    {
        mSuspended = false;
    }
}