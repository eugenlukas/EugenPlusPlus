#include <iostream>
#include <string>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include <chrono>
#include <fmt/core.h>
#include <fmt/color.h>
#include "Lexer.hpp"
#include "Helper.hpp"
#include "Parser.hpp"
#include "Compiler.hpp"

using namespace std::chrono_literals;

int main(int argc, char** argv)
{
    std::string text;
    std::string_view buildArg = argv[1];
    if (buildArg != "build" && buildArg != "run")
    {
        std::string error = std::string("'") + argv[1] + "' is not a valid build option. Use 'build' or 'run'\n";
        fmt::print(stderr, fmt::fg(fmt::color::indian_red) | fmt::emphasis::bold, error);
        return 1;
    }
    if (argc < 3)
    {
        std::cout << "No file to compile was given!\n";
        return 1;
    }

    std::filesystem::path filepath = argv[2];
    std::string filename = filepath.filename().replace_extension("");

    // Check if the file exists and is a regular file
    if (std::filesystem::exists(filepath) && std::filesystem::is_regular_file(filepath))
    {
        std::ifstream file(filepath);
        if (!file)
        {
            std::cout << "Failed to open the file.\n";
            return 1;
        }
        // Read file content into a string
        std::string content((std::istreambuf_iterator<char>(file)),
            std::istreambuf_iterator<char>());
        text = content;
    }

    // Check for empty input with or without whitespace characters
    std::string trimText = text;
    trimText.erase(std::remove_if(trimText.begin(), trimText.end(), [](unsigned char c) { return std::isspace(c); }), trimText.end());
    if (trimText.empty())
        return 0;

    // info
    fmt::print(fmt::fg(fmt::color::cyan) | fmt::emphasis::bold, "Compiling");
    std::cout << " \"" << filepath.string() << "\"\n";

    // start timer
    auto t1 = std::chrono::high_resolution_clock::now();

    // Generate tokens
    Lexer lexer(std::filesystem::path(argv[2]).filename().string(), text);
    MakeTokensResult tokenResult = lexer.MakeTokens();
    if (tokenResult.error != nullptr)
    {
        Helper::PrintErrorString(tokenResult.error.get());
        return 1;
    }

    // Print tokenResult when wished
    if (Helper::argv_has(argc, argv, "--tokens"))
        std::cout << "Token result: " << Helper::TokenVectorToString(tokenResult.tokens) << std::endl;

    // Generate AST
    Parser parser(tokenResult.tokens);
    ParseResult ast = parser.Parse();
    parser.PrintWarnings();
    if (ast.HasError())
    {
        Helper::PrintErrorString(ast.GetErrorPtr());
        return 1;
    }
        
    // Print ast when wished
    if (Helper::argv_has(argc, argv, "--ast"))
        std::cout << "AST:\n" << ast.GetNode()->Repr() << std::endl;

    // Compile
    auto filepathNoEndfile(filepath);
    auto absoluteFilepathNoEndfile = std::filesystem::canonical(filepathNoEndfile);
    auto absoluteFilepathNoEndfileExtension = std::filesystem::canonical(filepath).replace_extension("");
    absoluteFilepathNoEndfile.remove_filename();
    bool dumpIR = Helper::argv_has(argc, argv, "--dumpIR");
    bool bareMetal = Helper::argv_has(argc, argv, "--baremetal");

    Compiler compiler(bareMetal);
    compiler.SetMainFilepath(filepath.string());
    bool success = compiler.GenerateIR(ast.GetNode(), dumpIR);

    auto t2 = std::chrono::high_resolution_clock::now();
    std::chrono::duration<double, std::milli> ms_duration = t2 - t1;
    bool useSeconds = ms_duration > 1s;
    std::string timeString = useSeconds ? std::to_string(ms_duration.count()  / 1000) + "s." : std::to_string(ms_duration.count()) + "ms.";

    if (!success)
    {
        std::cerr << "Compilation aborted due to invalid generated IR in " << timeString << "\n";
        return 1;
    }
    else
    {
        std::string text("Compiled ");
        fmt::print(fmt::fg(fmt::color::lime_green) | fmt::emphasis::bold, text);
        std::cout << "\"" << filepath.string() << "\" in " + timeString + "\n";
    }
    compiler.EmitObjectFile(absoluteFilepathNoEndfileExtension.string() + ".o");
    if(!bareMetal && !Helper::argv_has(argc, argv, "--o"))
        compiler.LinkObjectFile(absoluteFilepathNoEndfile, filename);


    // run file when wished
    if (buildArg == "run")
    {
        if (bareMetal || Helper::argv_has(argc, argv, "--o"))
        {
            fmt::print(fmt::fg(fmt::color::yellow) | fmt::emphasis::bold, "Cannot use build option 'run' when using option '--o' or '--baremetal'\n");
            return 0;
        }

        std::filesystem::path exePath = std::filesystem::path(absoluteFilepathNoEndfile) / "program";
#ifdef _WIN32
        exePath += ".exe";
#endif

        std::string runCmd = "\"" + exePath.make_preferred().string() + "\"";

        std::cout << "\n";

        int exitCode = std::system(runCmd.c_str());
        return exitCode;
    }
}