/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Format.h>
#include <AK/Vector.h>
#include <LibCore/Process.h>
#include <LibCore/ProcessGenode.h>
#include <LibMain/Main.h>
#include <UI/Genode/Bridge.h>

#include <stdlib.h>
#include <string.h>

using ServiceMain = ErrorOr<int> (*)(Main::Arguments);

ErrorOr<int> ladybird_main_WebContent(Main::Arguments);
ErrorOr<int> ladybird_main_RequestServer(Main::Arguments);
ErrorOr<int> ladybird_main_ImageDecoder(Main::Arguments);
ErrorOr<int> ladybird_main_Compositor(Main::Arguments);
ErrorOr<int> ladybird_main_Hub(Main::Arguments);
ErrorOr<int> ladybird_main_MediaServer(Main::Arguments);
ErrorOr<int> ladybird_main_AudioServer(Main::Arguments);

// LibMain's main(), which Genode does not call: the component starts in Libc::Component::construct().
ErrorOr<int> ladybird_main(Main::Arguments)
{
    return 0;
}

// What LibMain's main() does around ladybird_main()
static int run_main(int argc, char** argv, ServiceMain service_main)
{
    Vector<StringView> arguments;
    for (int i = 0; i < argc; ++i)
        arguments.append({ argv[i], strlen(argv[i]) });

    auto result = service_main({ .argc = argc, .argv = argv, .strings = arguments.span() });
    if (result.is_error()) {
        warnln("\033[31;1mRuntime error\033[0m: {}", result.error());
        return Main::return_code_for_errors();
    }
    return result.value();
}

template<ServiceMain service_main>
static int entry(int argc, char** argv)
{
    return run_main(argc, argv, service_main);
}

// The Hub is the browser's own process: the component ends with it.
// Ends the component with the Hub, see Component.cpp
[[noreturn]] void ladybird_genode_exit(int code);

static int hub_entry(int argc, char** argv)
{
    Core::Process::terminate_immediately(run_main(argc, argv, ladybird_main_Hub));
}

namespace LadybirdGenode {

void install_platform_ui();

int start_browser(int argc, char** argv)
{
    Core::register_in_process_executable("ladybird-render"sv, entry<ladybird_main_WebContent>);
    Core::register_in_process_executable("ladybird-net"sv, entry<ladybird_main_RequestServer>);
    Core::register_in_process_executable("ladybird-image"sv, entry<ladybird_main_ImageDecoder>);
    Core::register_in_process_executable("ladybird-gpu"sv, entry<ladybird_main_Compositor>);
    Core::register_in_process_executable("ladybird-media"sv, entry<ladybird_main_MediaServer>);
    Core::register_in_process_executable("ladybird-audio"sv, entry<ladybird_main_AudioServer>);
    Core::register_in_process_executable("ladybird"sv, hub_entry);
    Core::set_in_process_component_exit(ladybird_genode_exit);

    install_platform_ui();

    // The Hub runs on a thread like the helpers do, which keeps the stack of each service a thread's stack.
    Vector<ByteString> arguments;
    for (int i = 1; i < argc; ++i)
        arguments.append(argv[i]);
    auto hub = Core::Process::spawn({ .executable = "ladybird"sv, .arguments = arguments });
    if (hub.is_error()) {
        warnln("Could not start the Hub: {}", hub.error());
        return 1;
    }
    return 0;
}

}
