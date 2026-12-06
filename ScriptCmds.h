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
        using StringView = std::string_view;
        using SV = StringView;

        //
        // open script for processing
        //
        bool Open(const String& fileName);

        //
        // continue running current script
        //
        void Run();

        //
        // suspend the current script
        //
        void Suspend();

        //
        // resume execution of the script
        //
        void Resume();

        //
        // set name = func in the environment
        //
        template <typename F>
        void Set(SV name, F func)
        {
            mEnvironment[name] = MakeProcedure(std::function(func));
        }

        //
        // generate error message
        //
        void Error(const char* msg);

        //
        // execute single command
        //
        void Execute(SV cmd);

    private:

        template <size_t ...S> using IndexSequence = std::index_sequence<S...>;
        template <typename ...T> using IndexSequenceFor = std::make_index_sequence<sizeof...(T)>;
        template <typename T> using Function = std::function<T>;
        template <typename ...T> using Map = std::map<T...>;
        template <typename T> using Vector = std::vector<T>;
        using Lines = Vector<String>;
        using StringList = Vector<StringView>;
        using Procedure = Function<void(StringList&)>;
        using SymbolTable = Map<StringView, Procedure>;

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

        // generate procedure call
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

        // generate procedure call
        template <typename R, typename ...Args>
        static Procedure MakeProcedure(Function<R(Args...)> func)
        {
            return MakeProcedure(IndexSequenceFor<Args...>(), func);
        }

        bool mSuspended{};              // is currently suspended?
        Lines mLines;                   // lines of the script file
        size_t mPos{};                  // current position in script
        String mFileName;               // filename of script file
        SymbolTable mEnvironment;       // environment of values

        static String ParseString(SV arg);
        static SV ParseStringView(SV arg);
    };

    extern ScriptCmds gScript;
    void InitFunctions(ScriptCmds* s);
}