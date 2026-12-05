/*
 * Copyright (c) 2026, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

namespace Genode { struct Env; }

// Opens the window of the browser on a thread of its own, which starts the browser
void ladybird_genode_create_window(Genode::Env&, int argc, char** argv);
