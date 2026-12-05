/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

// On Genode, the helper processes of the browser are threads of its one component: Process::spawn() starts the main
// function registered for the name of the executable on a thread of its own, with the arguments and environment it is
// given. The descriptors of the parent are those of the child, so file actions that pass descriptors are moot.

#include <AK/ByteString.h>
#include <AK/Optional.h>
#include <AK/StringView.h>
#include <LibCore/Export.h>
#include <LibCore/Forward.h>

namespace Core {

using InProcessMain = int (*)(int argc, char** argv);

CORE_API void register_in_process_executable(StringView name, InProcessMain);

// The value of a variable of the environment that the thread's process was spawned with.
CORE_API Optional<StringView> in_process_environment_variable(StringView name);

// How the component ends when the process it spawned (the browser) terminates immediately. A helper process, spawned by
// another, ends only its thread then.
CORE_API void set_in_process_component_exit(void (*)(int status));

}
