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

#include "StringUtils.h"

#include <charconv>
#include <stdexcept>
#include <fstream>
#include <sstream>
#include <numeric>
#include <algorithm>
#include <cctype>
#include <assert.h>

namespace VCC
{
    int ParseInt(std::string_view sv)
    {
        int value;
        auto end = sv.data() + sv.size();
        auto [p, e] = std::from_chars(sv.data(), end, value);
        if (e != std::errc{}) throw std::invalid_argument("stoi");
        if (p != end) throw std::invalid_argument("trailing chars");
        return value;
    }

    //////////////////////////////////////////////////////////////////////////

    double ParseDouble(std::string_view sv)
    {
        double value;
        auto end = sv.data() + sv.size();
        auto [p, e] = std::from_chars(sv.data(), end, value);
        if (e != std::errc{}) throw std::invalid_argument("stod");
        if (p != end) throw std::invalid_argument("trailing chars");
        return value;
    }

    //////////////////////////////////////////////////////////////////////////

    std::string_view TrimWs(std::string_view sv)
    {
        auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
        auto copy = sv;

        while (!copy.empty() && ws(copy.front()))
            copy.remove_prefix(1);

        while (!copy.empty() && ws(copy.back()))
            copy.remove_suffix(1);

        return copy;
    }

    //////////////////////////////////////////////////////////////////////////

    std::vector<std::string> LoadTextFile(const std::string& path)
    {
        std::ifstream file(path);
        if (!file) return {};

        std::vector<std::string> lines;
        std::string line;
        while (std::getline(file, line)) 
        {
            if (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
                line.pop_back();
            lines.push_back(std::move(line));
        }
        return lines;
    }

    //////////////////////////////////////////////////////////////////////////

    std::string ToLower(const std::string& str)
    {
        std::string lower(str);
        for (size_t i = 0; i < str.size(); ++i)
            lower[i] = (char)std::tolower(lower[i]);
        return lower;
    }

    //////////////////////////////////////////////////////////////////////////

    std::vector<std::string> SplitPath(const std::string& path)
    {
        std::vector<std::string> names;
        std::string_view sv(path);

        // take unc or root path first
        if (sv.size() >= 2 && sv[0] == '\\' && sv[1] == '\\')
        {
            names.emplace_back("\\\\");
            sv.remove_prefix(2);
        }
        else if (!sv.empty() && sv[0] == '/')
        {
            names.emplace_back("/");
            sv.remove_prefix(1);
        }

        while (!sv.empty())
        {
            auto slash = sv.find_first_of("/\\");
            auto comp = slash == std::string_view::npos ? sv : sv.substr(0, slash);
            sv.remove_prefix((slash == std::string_view::npos) ? sv.size() : slash + 1);

            // ignore empty and .
            if (comp.empty() || comp == ".") continue;

            // if win drive letter, convert to lwr
            if (comp.size() == 2 && comp[1] == ':')
                names.push_back(ToLower(std::string(comp)));
            else
                names.emplace_back(comp);
        }
        return names;
    }

    //////////////////////////////////////////////////////////////////////////

    std::string JoinPath(std::string_view base, const std::vector<std::string>& path)
    {
        std::string result;
        auto it = path.begin();
        auto hasSlash = [](auto c) { return !c.empty() && (c.back() == '/' || c.back() == '\\'); };

        // take unc path or root path
        if (base.empty() && it != path.end() && (*it == "\\\\" || *it == "/" || *it == "\\"))
        {
            result = *it;
            ++it;
        }
        else result = base;

        // make space
        result.reserve(std::accumulate(path.begin(), path.end(), result.size(),
            [](auto s, auto& c) { return s + c.size() + 1; }));

        for (;it != path.end(); ++it) 
        {
            // skip . and empty components
            if (*it == "." || (*it).empty())
                continue;

            // ".." pops the previous component
            if (*it == "..")
            {
                auto lastSep = result.find_last_of("/\\");
                if (lastSep != std::string::npos)
                    result.resize(lastSep);
                continue;
            }

            // append a path if not already there
            if (!result.empty() && !hasSlash(result)) result += '/';

            // strip trailing
            std::string_view comp = *it;
            while (hasSlash(comp)) comp.remove_suffix(1);

            // append component
            result += comp;
        }

        return result;
    }

    //////////////////////////////////////////////////////////////////////////

    std::string JoinPath(const std::vector<std::string>& path)
    {
        return JoinPath("", path);
    }

    //////////////////////////////////////////////////////////////////////////

    std::vector<std::string_view> Tokenize(std::string_view s, char c)
    {
        std::vector<std::string_view> tokens;
        while (true) 
        {
            auto start = s.find_first_not_of(c);
            if (start == std::string_view::npos) break;
            auto end = start;
            if (s[start] == '"')
            {
                end = start + 1;
                while (end < s.size())
                {
                    if (s[end] == '\\') end += 2;
                    else if (s[end] == '"') 
                    {
                        ++end; 
                        break;
                    }
                    ++end;
                }
            }
            else
            {
                end = s.find_first_of(c, start);
                if (end == std::string_view::npos) end = s.size();
            }
            tokens.push_back(s.substr(start, end - start));
            s.remove_prefix(end);
        }
        return tokens;
    }

    //////////////////////////////////////////////////////////////////////////

#if USE_DEBUG_TESTS
    bool UtilsTest()
    {
        assert(JoinPath({}) == "");                                             // check empty
        assert(JoinPath({ "/" }) == "/");                                       // check root path
        assert(JoinPath({ "\\\\" }) == "\\\\");                                 // check unc path
        assert(JoinPath("",{ "a" }) == "a");                                    // one element
        assert(JoinPath({ "/", "src", "test" }) == "/src/test");                // root path + elems
        assert(JoinPath({ "\\\\", "fas", "temp" }) == "\\\\fas/temp");          // unc path + dir
        assert(JoinPath({ "/", "a", ".", "b" }) == "/a/b");                     // strip .
        assert(JoinPath({ "c:", "base", "dir" }) == "c:/base/dir");             // drive letter
        assert(JoinPath("C:/base", { "dir", "file" }) == "C:/base/dir/file");   // base + dir/file
        assert(JoinPath("/home", { "user", "me.txt" }) == "/home/user/me.txt"); // root + dir/file
        assert(JoinPath("c:/base/", { "a", "b" }) == "c:/base/a/b");            // tailing /
        assert(JoinPath("/home/", { "user/" }) == "/home/user");                // handle extra /
        assert(JoinPath({ ".", "." }) == "");                                   // all dots = empty
        assert(JoinPath("base", { ".", "file" }) == "base/file");               // strip .
        assert(JoinPath("//", { "a" }) == "//a");                               // network path
        assert(JoinPath("", { "/", "", "file" }) == "/file");                   // ignore empty
        assert(JoinPath("", { "\\", "a" }) == "\\a");                           // wierd path
        assert(JoinPath("/a/b/c", SplitPath("../../d")) == "/a/d");             // reduce .. on base
        assert(JoinPath(SplitPath("c:/base/../a/b")) == "c:/a/b");              // reduce ..
        assert(JoinPath(SplitPath("/home/user")) == "/home/user");              // check root path
        assert(JoinPath(SplitPath("\\\\host\\share")) == "\\\\host/share");     // check unc path
        assert(JoinPath(SplitPath("c:/base/dir")) == "c:/base/dir");            // check win path
        assert(JoinPath(SplitPath("a/./b//c")) == "a/b/c");                     // check stupid path
        assert(JoinPath(SplitPath("c:\\base\\dir")) == "c:/base/dir");          // path conversion
        assert(SplitPath("a/./b//c") == (std::vector<std::string>{"a", "b", "c"})); // no . or empty
        assert(Tokenize(" a \"b \"  c ",' ') == (std::vector<std::string_view>{ "a", "\"b \"", "c" })); // tokenize with strings
        return true;
    }

    static bool gTestUtils = UtilsTest();
#endif
}