/*
 * \brief  sensor_manager: Android's sensor manager for the phone's daemons
 * \date   2026-12-15
 *
 * Serves the AIDL interface android.frameworks.sensorservice.ISensorManager
 * (version 1) as an Android_binder service, which on Android lives in
 * system_server. The vendor's libsensorndkbridge, e.g. in gpsd, waits for
 * it. Its sensor list is empty, and the default sensor of every type does
 * not exist.
 *
 * With '+ sensor_hal' in the config, it is a client of the sensor HAL
 * (android.hardware.sensors.ISensors/default) and logs the HAL's sensors.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_ram_dataspace.h>
#include <base/attached_rom_dataspace.h>
#include <base/heap.h>
#include <base/session_object.h>
#include <libc/component.h>
#include <root/component.h>
#include <timer_session/connection.h>

#include <android_binder/client.h>
#include <android_binder/parcel.h>
#include <android_binder/ring.h>
#include <android_binder_session/android_binder_session.h>

namespace Sensor_manager {

	using namespace Genode;

	struct Session_component;
	struct Root;
	struct Sensor_hal;
	struct Main;

	/* the methods of ISensorManager in declaration order */
	enum Code : uint32_t {
		CREATE_ASHMEM_DIRECT_CHANNEL = 1, CREATE_EVENT_QUEUE,
		CREATE_GRALLOC_DIRECT_CHANNEL, GET_DEFAULT_SENSOR, GET_SENSOR_LIST };

	enum { RESULT_NOT_EXIST = 1 };   /* ISensorManager's service-specific error */

	static char const *name(uint32_t code)
	{
		switch (code) {
		case CREATE_ASHMEM_DIRECT_CHANNEL:  return "createAshmemDirectChannel";
		case CREATE_EVENT_QUEUE:            return "createEventQueue";
		case CREATE_GRALLOC_DIRECT_CHANNEL: return "createGrallocDirectChannel";
		case GET_DEFAULT_SENSOR:            return "getDefaultSensor";
		case GET_SENSOR_LIST:               return "getSensorList";
		}
		return "unknown";
	}
}


struct Sensor_manager::Session_component
:
	Session_object<Android_binder_session::Session>
{
	Env &_env;

	Accounted_ram_allocator _ram { _env.ram(), _ram_quota_guard(), _cap_quota_guard() };

	/* transaction area, then the callback ring that no call uses yet */
	Attached_ram_dataspace _ds { _ram, _env.rm(), TXN_SIZE + RING_SIZE };

	unsigned _calls[GET_SENSOR_LIST + 1] { };

	Session_component(Env &env, Resources const &resources, Label const &label)
	:
		Session_object(env.ep(), resources, label), _env(env)
	{
		Android_binder::Ring(_ds.local_addr<uint8_t>() + TXN_SIZE, RING_SIZE).init();
	}

	/* the reply of 'code', status and results */
	binder_status_t _reply(uint32_t code, AParcel *out)
	{
		auto status = [&] (AStatus *s) {
			binder_status_t const r = AParcel_writeStatusHeader(out, s);
			AStatus_delete(s);
			return r;
		};

		switch (code) {

		case GET_SENSOR_LIST:
		{
			binder_status_t const r = status(AStatus_newOk());
			if (r != STATUS_OK) return r;
			return AParcel_writeParcelableArray(out, nullptr, 0, nullptr);
		}

		case GET_DEFAULT_SENSOR:
			return status(AStatus_fromServiceSpecificError(RESULT_NOT_EXIST));

		case CREATE_EVENT_QUEUE:
		case CREATE_ASHMEM_DIRECT_CHANNEL:
		case CREATE_GRALLOC_DIRECT_CHANNEL:
			return status(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
		}
		return STATUS_UNKNOWN_TRANSACTION;
	}

	/* Android_binder_session::Session */

	Dataspace_capability dataspace() override { return _ds.cap(); }

	void callback_sigh(Signal_context_capability) override { }

	Transact_result transact(uint32_t, uint32_t code, uint32_t flags, uint32_t len) override
	{
		if (code <= GET_SENSOR_LIST && _calls[code]++ == 0)
			log(label(), ": ", name(code), " (logged once)");
		else if (code > GET_SENSOR_LIST)
			warning(label(), ": unknown transaction ", code);

		if (len > TXN_SIZE) return { STATUS_BAD_VALUE, 0 };

		AParcel *out = Android_binder::parcel_create();
		if (!out) return { STATUS_NO_MEMORY, 0 };

		binder_status_t const status = _reply(code, out);

		uint32_t reply_len = 0;
		if (!(flags & FLAG_ONEWAY) && status == STATUS_OK) {
			size_t const size = Android_binder::parcel_size(out);
			if (size <= TXN_SIZE) {
				Genode::memcpy(_ds.local_addr<uint8_t>(), Android_binder::parcel_data(out), size);
				reply_len = uint32_t(size);
			}
		}
		AParcel_delete(out);
		return { status, reply_len };
	}
};


struct Sensor_manager::Root : Root_component<Session_component>
{
	Env &_env;

	Create_result _create_session(char const *args) override
	{
		Session_label const label    = label_from_args(args);
		Session_label const instance = label.last_element();

		if (instance != "android.frameworks.sensorservice.ISensorManager/default") {
			warning("denied instance '", instance, "' of ", label);
			return Session_error::DENIED;
		}
		return *new (md_alloc())
			Session_component(_env, session_resources_from_args(args), label);
	}

	Root(Env &env, Allocator &md_alloc)
	: Root_component<Session_component>(env.ep(), md_alloc), _env(env) { }
};


/*
 * Client of the sensor HAL: ISensors of android.hardware.sensors (AIDL)
 */
struct Sensor_manager::Sensor_hal
{
	/* the methods of ISensors in declaration order */
	enum Code : uint32_t {
		ACTIVATE = 1, BATCH, CONFIG_DIRECT_REPORT, FLUSH, GET_SENSORS_LIST,
		INITIALIZE };

	using Client_conn = Android_binder::Client_conn;

	Env &_env;

	Timer::Connection _timer { _env };

	Signal_handler<Sensor_hal> _retry_handler { _env.ep(), *this, &Sensor_hal::_connect };

	Client_conn _hal { _env, "android.hardware.sensors.ISensors/default" };

	/* the HAL's program exports the instance after it is up: retry */
	void _connect()
	{
		switch (_hal.open()) {
		case Client_conn::Open_result::OK:     _log_sensors(); return;
		case Client_conn::Open_result::DENIED: _timer.trigger_once(500*1000); return;
		case Client_conn::Open_result::FAILED: error("sensor HAL: session failed"); return;
		}
	}

	using Text = String<128>;

	static Text _read_string(AParcel const *p)
	{
		char buf[128] { };
		struct Buf { char *ptr; size_t len; } b { buf, sizeof(buf) };

		auto alloc = [] (void *data, int32_t len, char **out) {
			Buf &b = *(Buf *)data;
			if (len < 0 || size_t(len) > b.len) return false;
			*out = b.ptr;
			return true;
		};
		return AParcel_readString(p, &b, alloc) == STATUS_OK ? Text(Cstring(buf)) : Text("?");
	}

	/* one SensorInfo: its size, then the fields in declaration order */
	static void _log_sensor_info(AParcel const *p)
	{
		int32_t const start = AParcel_getDataPosition(p);

		int32_t size = 0, handle = 0, version = 0, type = 0, min_delay = 0,
		        fifo_reserved = 0, fifo_max = 0, max_delay = 0, flags = 0;
		float   max_range = 0, resolution = 0, power = 0;

		AParcel_readInt32(p, &size);
		AParcel_readInt32(p, &handle);
		Text const name   = _read_string(p);
		Text const vendor = _read_string(p);
		AParcel_readInt32(p, &version);
		AParcel_readInt32(p, &type);
		Text const type_name = _read_string(p);
		AParcel_readFloat(p, &max_range);
		AParcel_readFloat(p, &resolution);
		AParcel_readFloat(p, &power);
		AParcel_readInt32(p, &min_delay);
		AParcel_readInt32(p, &fifo_reserved);
		AParcel_readInt32(p, &fifo_max);
		(void)_read_string(p);                       /* requiredPermission */
		AParcel_readInt32(p, &max_delay);
		AParcel_readInt32(p, &flags);

		log("sensor ", Hex(handle), " '", name, "' (", vendor, ") type ", type,
		    " ", type_name, " range ", max_range, " resolution ", resolution,
		    " delay ", min_delay, "-", max_delay, " us flags ", Hex(flags));

		AParcel_setDataPosition(p, start + size);   /* fields of later versions */
	}

	void _log_sensors()
	{
		AParcel *in    = Android_binder::parcel_create();
		AParcel *reply = Android_binder::parcel_create();
		binder_status_t status = STATUS_OK;
		AStatus *result = nullptr;
		int32_t  count  = 0;

		if (!in || !reply
		 || _hal.transact(GET_SENSORS_LIST, *in, false, reply, &status) != Client_conn::Transact_result::OK
		 || status != STATUS_OK
		 || AParcel_readStatusHeader(reply, &result) != STATUS_OK
		 || !AStatus_isOk(result)
		 || AParcel_readInt32(reply, &count) != STATUS_OK) {
			error("sensor HAL: getSensorsList failed, status ", status);
		} else {
			log("sensor HAL: ", count, " sensors");
			for (int32_t i = 0; i < count; i++) {
				int32_t non_null = 0;
				AParcel_readInt32(reply, &non_null);
				if (non_null) _log_sensor_info(reply);
			}
		}
		if (result) AStatus_delete(result);
		if (reply)  AParcel_delete(reply);
		if (in)     AParcel_delete(in);
	}

	Sensor_hal(Env &env) : _env(env)
	{
		_timer.sigh(_retry_handler);
		_connect();
	}
};


struct Sensor_manager::Main
{
	Env &_env;

	Sliced_heap _sliced_heap { _env.ram(), _env.rm() };

	Root _root { _env, _sliced_heap };

	Attached_rom_dataspace _config { _env, "config" };

	Constructible<Sensor_hal> _hal { };

	Main(Env &env) : _env(env)
	{
		_env.parent().announce(_env.ep().manage(_root));

		if (_config.node().has_sub_node("sensor_hal"))
			_hal.construct(_env);
	}
};


void Libc::Component::construct(Libc::Env &env)
{
	static Sensor_manager::Main main(env);
}
