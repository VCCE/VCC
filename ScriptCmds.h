#pragma once

#include "StringUtils.h"

#include <vector>
#include <string>
#include <string_view>
#include <functional>
#include <stdexcept>
#include <map>
#include <variant>

namespace VCC
{
    struct ScriptCmds
    {
        using String = std::string;
        template <size_t ...S> using IndexSequence = std::index_sequence<S...>;
        template <typename ...T> using IndexSequenceFor = std::make_index_sequence<sizeof...(T)>;
        template <typename T> using Function = std::function<T>;
        template <typename ...T> using Map = std::map<T...>;
        template <typename T> using Vector = std::vector<T>;
        using StringView = std::string_view;
        using SV = StringView;
        using Lines = Vector<String>;
        using StringList = Vector<StringView>;
        using Procedure = Function<void(StringList&)>;
        using SymbolTable = Map<StringView, Procedure>;

        static String ParseString(SV arg);
        static SV ParseStringView(SV arg);

        // get argument string_view to argument type
        template <typename T> struct Get { static T Invoke(SV arg) { throw std::invalid_argument("unknown type"); } };
        template <> struct Get<int> { static int Invoke(SV arg) { return ParseInt(arg); } };
        template <> struct Get<size_t> { static int Invoke(SV arg) { return (size_t)ParseInt(arg); } };
        template <> struct Get<double> { static double Invoke(SV arg) { return ParseDouble(arg); } };
        template <> struct Get<const char*> { static String Invoke(SV arg) { return ParseString(arg); } };
        template <> struct Get<SV> { static SV Invoke(SV arg) { return ParseStringView(arg); } };

        // convert argument to expected type
        template <typename T> static T ToArg(T v) { return v; }
        static const char* ToArg(const String& s) { return s.c_str(); }


        template <size_t... Index, typename ...Args>
        static Procedure MakeProcedure(IndexSequence<Index...>, Function<void(Args...)> func)
        {
            Procedure p = [func](const StringList& args)
            {
                if (args.size() < sizeof...(Args)) throw std::invalid_argument("not enough arguments");
                auto params = std::make_tuple(Get<Args>::Invoke(args[Index])...);
                std::apply([&](auto&&... a) { func(ToArg(a)...);}, params);
            };
            return p;
        }

        template <typename R, typename ...Args>
        static Procedure MakeProcedure(Function<R(Args...)> func)
        {
            return MakeProcedure(IndexSequenceFor<Args...>(), func);
        }

        bool Open(const String& fileName);
        void Run();
        void Suspend();
        void Resume();

        template <typename F>
        void Set(SV name, F func)
        {
            mEnvironment[name] = MakeProcedure(std::function(func));
        }

        void Error(const char* msg);
        void Execute(SV cmd);

    private:

        bool mSuspended{};
        Lines mLines;
        size_t mPos{};
        String mFileName;
        SymbolTable mEnvironment;

        StringList ParseList(SV line);

    };

    extern ScriptCmds gScript;
    void InitFunctions(ScriptCmds* s);
}