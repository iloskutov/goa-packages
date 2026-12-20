/*
 * \brief  VMM example for ARMv8 virtualization
 * \author Stefan Kalkowski
 * \date   2014-07-08
 */

/*
 * Copyright (C) 2014-2017 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#include <config.h>
#include <vm.h>
#include <base/attached_rom_dataspace.h>
#include <libc/component.h>
#include <base/env.h>
#include <base/heap.h>
#include <base/log.h>
#include <util/reconstructible.h>

#include <stdlib.h>

using namespace Genode;


struct Main
{
	Env                   &env;
	Heap                   heap       { env.ram(), env.rm()            };
	Attached_rom_dataspace config_rom { env, "config"                  };
	Signal_handler<Main>   handler    { env.ep(), *this, &Main::update };
	Vmm::Config            config     { heap                           };
	Constructible<Vmm::Vm> vm {};

	void update()
	{
		config_rom.update();
		config.update(config_rom.node());
		vm.construct(env, heap, config);
	}

	Main(Env &env) : env(env)
	{
		/* environment variables of the libraries, e.g. LIBDRM26_STATS */
		config_rom.node().for_each_sub_node("env", [&] (Node const &e) {
			using Value = String<256>;
			Value const key   = e.attribute_value("key",   Value());
			Value const value = e.attribute_value("value", Value());
			log("environment: ", key, "=", value);
			setenv(key.string(), value.string(), 1); });

		config_rom.sigh(handler);
		update();
	}

};


/* the Genode environment of libdrm26's GPU back end (virgl), exported */
Genode::Env *genode_env;


void Libc::Component::construct(Libc::Env &env)
{
	genode_env = &env;
	static Main m(env);
}
